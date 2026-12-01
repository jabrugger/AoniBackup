#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod format;
mod modals;
mod platform;
mod worker;

use std::collections::{HashMap, HashSet};
use std::time::{Duration, Instant};

use aoni_core::{
    FileEntry, LogEntry, RepositoryConfig, RunStatus, SnapshotSummary, TaskConfig, TaskRunRecord,
    scheduler,
};
use eframe::egui;
use jiff::Timestamp;
use jiff::tz::TimeZone;
use tray_icon::menu::MenuEvent;
use tray_icon::{MouseButton, MouseButtonState, TrayIconEvent};

use crate::format::{describe_schedule, format_bytes, format_duration_ms, format_timestamp_local};
use crate::modals::{
    AddRepoDialog, StorageKind, TaskEditorDialog, TaskModalAction, render_task_modal,
};
use crate::platform::{TrayHandle, create_tray, generate_icon_rgba, get_autostart, set_autostart};
use crate::worker::{
    PreviewContent, PreviewData, WorkRequest, WorkResponse, WorkerBridge, open_default_store,
};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tab {
    Tasks,
    Explorer,
    Destinations,
    Runs,
}

struct StatusBanner {
    text: String,
    is_error: bool,
    created: Instant,
}

struct AoniApp {
    tab: Tab,
    worker: WorkerBridge,
    tray: Option<TrayHandle>,
    allow_exit: bool,
    autostart: bool,

    // Persisted state loaded from SQLite
    repos: Vec<RepositoryConfig>,
    tasks: Vec<TaskConfig>,
    runs: Vec<TaskRunRecord>,
    active_task_ids: HashSet<String>,
    checking_repo_ids: HashSet<String>,

    // Dialogs
    task_dialog: TaskEditorDialog,
    add_repo_dialog: AddRepoDialog,
    recovery_key_popup: Option<(String, String)>, // (repo_name, key)

    // Explorer state
    explorer_repo_id: Option<String>,
    snapshots: Vec<SnapshotSummary>,
    loading_snapshots: bool,
    selected_snapshot_id: Option<String>,
    files: Vec<FileEntry>,
    filtered_indices: Vec<usize>,
    loading_files: bool,
    search_query: String,
    selected_file_path: Option<String>,
    preview: Option<PreviewData>,
    preview_texture: Option<egui::TextureHandle>,
    loading_preview: bool,
    busy_explorer_op: bool,

    // Runs & Logs state
    expanded_run_id: Option<String>,
    run_logs: HashMap<String, Vec<LogEntry>>,

    // Feedback
    banner: Option<StatusBanner>,
}

impl AoniApp {
    fn new(cc: &eframe::CreationContext<'_>) -> Self {
        apply_visuals(&cc.egui_ctx);
        let worker = WorkerBridge::spawn(cc.egui_ctx.clone());
        let tray = create_tray().ok();

        let mut app = Self {
            tab: Tab::Tasks,
            worker,
            tray,
            allow_exit: false,
            autostart: get_autostart(),
            repos: Vec::new(),
            tasks: Vec::new(),
            runs: Vec::new(),
            active_task_ids: HashSet::new(),
            checking_repo_ids: HashSet::new(),
            task_dialog: TaskEditorDialog::default(),
            add_repo_dialog: AddRepoDialog::default(),
            recovery_key_popup: None,
            explorer_repo_id: None,
            snapshots: Vec::new(),
            loading_snapshots: false,
            selected_snapshot_id: None,
            files: Vec::new(),
            filtered_indices: Vec::new(),
            loading_files: false,
            search_query: String::new(),
            selected_file_path: None,
            preview: None,
            preview_texture: None,
            loading_preview: false,
            busy_explorer_op: false,
            expanded_run_id: None,
            run_logs: HashMap::new(),
            banner: None,
        };
        app.reload_from_db();
        app
    }

    fn notify(&mut self, text: impl Into<String>, is_error: bool) {
        self.banner = Some(StatusBanner {
            text: text.into(),
            is_error,
            created: Instant::now(),
        });
    }

    fn reload_from_db(&mut self) {
        match open_default_store() {
            Ok(store) => {
                if let Ok(r) = store.list_repositories() {
                    self.repos = r;
                }
                if let Ok(t) = store.list_tasks() {
                    self.tasks = t;
                }
                if let Ok(runs) = store.list_runs(None, 50) {
                    self.runs = runs;
                }
                if self.explorer_repo_id.is_none() {
                    self.explorer_repo_id = self.repos.first().map(|r| r.id.clone());
                }
            }
            Err(e) => self.notify(format!("Error al abrir SQLite: {e}"), true),
        }
    }

    fn rebuild_file_filter(&mut self) {
        let q = self.search_query.trim().to_lowercase();
        self.filtered_indices.clear();
        for (i, f) in self.files.iter().enumerate() {
            if q.is_empty() || f.path.to_lowercase().contains(&q) {
                self.filtered_indices.push(i);
            }
        }
    }

    fn trigger_load_snapshots(&mut self, repo_id: String, force_reopen: bool) {
        self.explorer_repo_id = Some(repo_id.clone());
        self.loading_snapshots = true;
        self.snapshots.clear();
        self.selected_snapshot_id = None;
        self.files.clear();
        self.filtered_indices.clear();
        self.selected_file_path = None;
        self.preview = None;
        self.preview_texture = None;
        let _ = self.worker.tx.send(WorkRequest::LoadSnapshots {
            repo_id,
            force_reopen,
        });
    }

    fn poll_tray_events(&mut self, ctx: &egui::Context) {
        if let Some(ref tray) = self.tray {
            while let Ok(ev) = MenuEvent::receiver().try_recv() {
                if ev.id == tray.show_id {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Visible(true));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Minimized(false));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Focus);
                } else if ev.id == tray.quit_id {
                    self.allow_exit = true;
                    ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                }
            }
            while let Ok(ev) = TrayIconEvent::receiver().try_recv() {
                if let TrayIconEvent::Click {
                    button: MouseButton::Left,
                    button_state: MouseButtonState::Up,
                    ..
                } = ev
                {
                    ctx.send_viewport_cmd(egui::ViewportCommand::Visible(true));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Minimized(false));
                    ctx.send_viewport_cmd(egui::ViewportCommand::Focus);
                }
            }
        }
    }

    fn poll_worker_responses(&mut self, ctx: &egui::Context) {
        while let Ok(resp) = self.worker.rx.try_recv() {
            match resp {
                WorkResponse::TaskStarted {
                    task_id,
                    task_name,
                    scheduled,
                } => {
                    self.active_task_ids.insert(task_id);
                    let src = if scheduled { "programado" } else { "manual" };
                    self.notify(format!("Iniciando backup {src}: \"{task_name}\"..."), false);
                }
                WorkResponse::TaskFinished { task_id, result } => {
                    self.active_task_ids.remove(&task_id);
                    self.reload_from_db();
                    match result {
                        Ok(run) => {
                            let err = run.status == RunStatus::Failed;
                            self.notify(
                                format!(
                                    "Tarea \"{}\" finalizada: {} ({})",
                                    run.task_name,
                                    run.status.as_str(),
                                    run.summary.unwrap_or_default()
                                ),
                                err,
                            );
                        }
                        Err(e) => self.notify(format!("Error al ejecutar tarea: {e}"), true),
                    }
                }
                WorkResponse::RepositoryAdded {
                    result,
                    auto_select_in_task,
                } => {
                    self.add_repo_dialog.saving = false;
                    match result {
                        Ok((repo, key)) => {
                            self.add_repo_dialog.open = false;
                            self.reload_from_db();
                            if auto_select_in_task
                                && !self.task_dialog.selected_repo_ids.contains(&repo.id)
                            {
                                self.task_dialog.selected_repo_ids.push(repo.id.clone());
                            }
                            if self.tab == Tab::Explorer {
                                self.trigger_load_snapshots(repo.id.clone(), true);
                            }
                            self.recovery_key_popup = Some((repo.name, key));
                        }
                        Err(e) => self.notify(format!("Error al crear destino: {e}"), true),
                    }
                }
                WorkResponse::CheckFinished {
                    repo_id,
                    repo_name,
                    result,
                } => {
                    self.checking_repo_ids.remove(&repo_id);
                    match result {
                        Ok(rep) => self.notify(
                            if rep.ok {
                                format!(
                                    "Integridad OK en \"{repo_name}\" ({})",
                                    format_duration_ms(rep.duration_ms as f64)
                                )
                            } else {
                                format!("Advertencia de integridad en \"{repo_name}\"")
                            },
                            !rep.ok,
                        ),
                        Err(e) => self.notify(format!("Error al verificar \"{repo_name}\": {e}"), true),
                    }
                }
                WorkResponse::SnapshotsLoaded { repo_id, result } => {
                    if self.explorer_repo_id.as_deref() != Some(&repo_id) {
                        continue;
                    }
                    self.loading_snapshots = false;
                    match result {
                        Ok(snaps) => {
                            let first_id = snaps.first().map(|s| s.id.clone());
                            self.snapshots = snaps;
                            if let Some(sid) = first_id {
                                self.selected_snapshot_id = Some(sid.clone());
                                self.loading_files = true;
                                let _ = self.worker.tx.send(WorkRequest::LoadFiles {
                                    repo_id,
                                    snapshot_id: sid,
                                });
                            }
                        }
                        Err(e) => self.notify(format!("Error al leer snapshots: {e}"), true),
                    }
                }
                WorkResponse::FilesLoaded {
                    snapshot_id,
                    result,
                    ..
                } => {
                    if self.selected_snapshot_id.as_deref() != Some(&snapshot_id) {
                        continue;
                    }
                    self.loading_files = false;
                    match result {
                        Ok(entries) => {
                            self.files = entries;
                            self.rebuild_file_filter();
                        }
                        Err(e) => self.notify(format!("Error al listar archivos: {e}"), true),
                    }
                }
                WorkResponse::PreviewLoaded { result } => {
                    self.loading_preview = false;
                    self.preview_texture = None;
                    match result {
                        Ok(data) => {
                            if let PreviewContent::Image {
                                width,
                                height,
                                ref rgba,
                            } = data.content
                            {
                                let color_img =
                                    egui::ColorImage::from_rgba_unmultiplied([width, height], rgba);
                                self.preview_texture = Some(ctx.load_texture(
                                    format!("preview:{}", data.path),
                                    color_img,
                                    egui::TextureOptions::LINEAR,
                                ));
                            }
                            self.preview = Some(data);
                        }
                        Err(e) => self.notify(format!("Error en vista previa: {e}"), true),
                    }
                }
                WorkResponse::FileOpened { result } => {
                    self.busy_explorer_op = false;
                    match result {
                        Ok((_path, size, ms)) => self.notify(
                            format!(
                                "Archivo abierto en solo lectura ({} en {}) sin extraer el backup",
                                format_bytes(size),
                                format_duration_ms(ms)
                            ),
                            false,
                        ),
                        Err(e) => self.notify(format!("No se pudo abrir archivo: {e}"), true),
                    }
                }
                WorkResponse::RestoreFinished { result } => {
                    self.busy_explorer_op = false;
                    match result {
                        Ok(rep) => self.notify(
                            format!(
                                "Restauración completada en {} -> {}",
                                format_duration_ms(rep.duration_ms as f64),
                                rep.destination
                            ),
                            false,
                        ),
                        Err(e) => self.notify(format!("Error al restaurar: {e}"), true),
                    }
                }
                WorkResponse::RunLogsLoaded { run_id, result } => match result {
                    Ok(logs) => {
                        self.run_logs.insert(run_id, logs);
                    }
                    Err(e) => self.notify(format!("Error al cargar logs: {e}"), true),
                },
            }
        }
    }

    fn render_tasks_tab(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label(
                egui::RichText::new(format!(
                    "{} tarea(s) · Deduplicación + Zstandard + Cifrado AES-256 activos",
                    self.tasks.len()
                ))
                .color(egui::Color32::from_rgb(148, 163, 184)),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui.button("+ Nueva tarea").clicked() {
                    self.task_dialog.open_new(&self.repos);
                }
            });
        });
        ui.add_space(10.0);

        if self.tasks.is_empty() {
            egui::Frame::group(ui.style())
                .inner_margin(28.0)
                .show(ui, |ui| {
                    ui.vertical_centered(|ui| {
                        ui.heading("Todavía no hay tareas de backup");
                        ui.add_space(6.0);
                        ui.label(
                            "Creá tu primera tarea ahora mismo: elegí qué carpetas respaldar y dónde guardarlas (podés crear destinos dentro del mismo asistente).",
                        );
                        ui.add_space(12.0);
                        if ui.button("+ Crear primera tarea").clicked() {
                            self.task_dialog.open_new(&self.repos);
                        }
                    });
                });
            return;
        }

        let repo_names: HashMap<&str, &str> = self
            .repos
            .iter()
            .map(|r| (r.id.as_str(), r.name.as_str()))
            .collect();
        let tz = TimeZone::system();
        let now = Timestamp::now();

        let mut run_id_req: Option<String> = None;
        let mut edit_task_req: Option<TaskConfig> = None;
        let mut delete_task_req: Option<(String, String)> = None;

        egui::ScrollArea::vertical().show(ui, |ui| {
            for task in &self.tasks {
                let is_running = self.active_task_ids.contains(&task.id);
                let last_run = self.runs.iter().find(|r| r.task_id == task.id);
                let last_ts = last_run.and_then(|r| r.started_at.parse::<Timestamp>().ok());
                let created_ts = task.created_at.parse::<Timestamp>().unwrap_or(now);
                let next_ts = if task.enabled {
                    scheduler::next_run(&task.schedule, last_ts, created_ts, now, &tz)
                } else {
                    None
                };

                egui::Frame::group(ui.style())
                    .inner_margin(12.0)
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.strong(egui::RichText::new(&task.name).size(15.5));
                            if !task.enabled {
                                status_pill(ui, "Pausada", egui::Color32::from_rgb(148, 163, 184));
                            } else if is_running {
                                ui.spinner();
                                status_pill(ui, "Respaldando...", egui::Color32::from_rgb(96, 165, 250));
                            } else if let Some(r) = last_run {
                                let col = match r.status {
                                    RunStatus::Success => egui::Color32::from_rgb(74, 222, 128),
                                    RunStatus::Partial => egui::Color32::from_rgb(251, 191, 36),
                                    RunStatus::Failed => egui::Color32::from_rgb(248, 113, 113),
                                    _ => egui::Color32::from_rgb(148, 163, 184),
                                };
                                status_pill(ui, r.status.as_str(), col);
                            } else {
                                status_pill(ui, "Sin ejecutar", egui::Color32::from_rgb(148, 163, 184));
                            }

                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui
                                    .add_enabled(!is_running, egui::Button::new("Eliminar"))
                                    .clicked()
                                {
                                    delete_task_req = Some((task.id.clone(), task.name.clone()));
                                }
                                if ui
                                    .add_enabled(!is_running, egui::Button::new("Editar"))
                                    .clicked()
                                {
                                    edit_task_req = Some(task.clone());
                                }
                                if ui
                                    .add_enabled(!is_running, egui::Button::new("▶ Respaldar ahora"))
                                    .clicked()
                                {
                                    run_id_req = Some(task.id.clone());
                                }
                            });
                        });

                        ui.add_space(4.0);
                        ui.horizontal_wrapped(|ui| {
                            ui.label(
                                egui::RichText::new(format!("Orígenes: {}", task.sources.join(" · ")))
                                    .small()
                                    .monospace(),
                            );
                        });

                        let dest_txt = task
                            .repository_ids
                            .iter()
                            .map(|id| *repo_names.get(id.as_str()).unwrap_or(&id.as_str()))
                            .collect::<Vec<_>>()
                            .join(", ");

                        ui.horizontal_wrapped(|ui| {
                            let muted = egui::Color32::from_rgb(148, 163, 184);
                            ui.label(egui::RichText::new(format!("Destinos: {dest_txt}")).small().color(muted));
                            ui.label(
                                egui::RichText::new(format!("·  {}", describe_schedule(&task.schedule)))
                                    .small()
                                    .color(muted),
                            );
                            if let Some(nt) = next_ts {
                                ui.label(
                                    egui::RichText::new(format!(
                                        "·  Próxima: {}",
                                        format_timestamp_local(&nt.to_string())
                                    ))
                                    .small()
                                    .color(egui::Color32::from_rgb(147, 197, 253)),
                                );
                            }
                            ui.label(
                                egui::RichText::new(format!(
                                    "·  Retención: {}d + {} mensuales distintas",
                                    task.retention.daily_min_days,
                                    task.retention.monthly_distinct_keep
                                ))
                                .small()
                                .color(muted),
                            );
                        });
                    });
                ui.add_space(6.0);
            }
        });

        if let Some(tid) = run_id_req {
            let _ = self.worker.tx.send(WorkRequest::RunTask {
                task_id: tid,
                scheduled: false,
            });
        }
        if let Some(t) = edit_task_req {
            self.task_dialog.open_edit(&t);
        }
        if let Some((tid, tname)) = delete_task_req {
            if let Ok(store) = open_default_store() {
                let _ = store.delete_task(&tid);
                self.reload_from_db();
                self.notify(format!("Tarea \"{tname}\" eliminada"), false);
            }
        }
    }

    fn render_explorer_tab(&mut self, ui: &mut egui::Ui) {
        if self.repos.is_empty() {
            egui::Frame::group(ui.style())
                .inner_margin(28.0)
                .show(ui, |ui| {
                    ui.vertical_centered(|ui| {
                        ui.heading("Todavía no hay destinos para explorar");
                        ui.add_space(6.0);
                        ui.label(
                            "Agregá un destino de almacenamiento nuevo o conectá uno existente con su Recovery Key para navegar y restaurar snapshots.",
                        );
                        ui.add_space(12.0);
                        if ui.button("+ Agregar o conectar destino").clicked() {
                            self.add_repo_dialog.open_fresh(false);
                        }
                    });
                });
            return;
        }

        // Top toolbar
        let mut repo_changed_to: Option<String> = None;
        let mut refresh_clicked = false;
        let mut open_selected_file = false;
        let mut restore_subpath: Option<Option<String>> = None;

        ui.horizontal(|ui| {
            ui.label("Destino:");
            let current_name = self
                .explorer_repo_id
                .as_deref()
                .and_then(|id| self.repos.iter().find(|r| r.id == id))
                .map(|r| format!("{} ({})", r.name, r.path))
                .unwrap_or_else(|| "Elegir destino...".into());

            egui::ComboBox::from_id_salt("explorer_repo_select")
                .selected_text(current_name)
                .width(340.0)
                .show_ui(ui, |ui| {
                    for r in &self.repos {
                        let sel = self.explorer_repo_id.as_deref() == Some(r.id.as_str());
                        if ui
                            .selectable_label(sel, format!("{} ({})", r.name, r.path))
                            .clicked()
                            && !sel
                        {
                            repo_changed_to = Some(r.id.clone());
                        }
                    }
                });

            if ui.button("Actualizar").clicked() {
                refresh_clicked = true;
            }
            if ui.button("+ Nuevo destino").clicked() {
                self.add_repo_dialog.open_fresh(false);
            }

            if self.selected_snapshot_id.is_some() {
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if ui
                        .add_enabled(!self.busy_explorer_op, egui::Button::new("Restaurar snapshot"))
                        .clicked()
                    {
                        restore_subpath = Some(None);
                    }
                    if let Some(ref fp) = self.selected_file_path {
                        if ui
                            .add_enabled(
                                !self.busy_explorer_op,
                                egui::Button::new("Restaurar selección"),
                            )
                            .clicked()
                        {
                            restore_subpath = Some(Some(fp.clone()));
                        }
                        if ui
                            .add_enabled(!self.busy_explorer_op, egui::Button::new("Abrir archivo"))
                            .clicked()
                        {
                            open_selected_file = true;
                        }
                    }
                });
            }
        });

        if let Some(rid) = repo_changed_to {
            self.trigger_load_snapshots(rid, false);
        } else if refresh_clicked {
            if let Some(rid) = self.explorer_repo_id.clone() {
                self.trigger_load_snapshots(rid, true);
            }
        }

        if open_selected_file {
            if let (Some(rid), Some(sid), Some(fp)) = (
                self.explorer_repo_id.clone(),
                self.selected_snapshot_id.clone(),
                self.selected_file_path.clone(),
            ) {
                self.busy_explorer_op = true;
                let _ = self.worker.tx.send(WorkRequest::OpenFile {
                    repo_id: rid,
                    snapshot_id: sid,
                    file_path: fp,
                });
            }
        }

        if let Some(sub) = restore_subpath {
            if let (Some(rid), Some(sid)) = (
                self.explorer_repo_id.clone(),
                self.selected_snapshot_id.clone(),
            ) {
                if let Some(dest) = rfd::FileDialog::new()
                    .set_title("Elegir carpeta destino para restaurar")
                    .pick_folder()
                {
                    self.busy_explorer_op = true;
                    self.notify("Restaurando archivos...", false);
                    let _ = self.worker.tx.send(WorkRequest::Restore {
                        repo_id: rid,
                        snapshot_id: sid,
                        subpath: sub,
                        destination: dest,
                    });
                }
            }
        }

        ui.separator();

        // 3-pane explorer: Snapshots | Virtualized Files | In-memory Preview
        let avail = ui.available_size();
        let left_w = 250.0_f32.min(avail.x * 0.25);
        let right_w = 340.0_f32.min(avail.x * 0.34);
        let mid_w = (avail.x - left_w - right_w - 24.0).max(240.0);

        ui.horizontal_top(|ui| {
            // Pane 1: Snapshots
            ui.allocate_ui_with_layout(
                egui::vec2(left_w, avail.y - 8.0),
                egui::Layout::top_down(egui::Align::LEFT),
                |ui| {
                    ui.horizontal(|ui| {
                        ui.strong(format!("Versiones ({})", self.snapshots.len()));
                        if self.loading_snapshots {
                            ui.spinner();
                        }
                    });
                    ui.separator();

                    let mut snap_clicked: Option<String> = None;
                    egui::ScrollArea::vertical()
                        .id_salt("snap_list")
                        .show(ui, |ui| {
                            if self.snapshots.is_empty() && !self.loading_snapshots {
                                ui.colored_label(
                                    egui::Color32::from_rgb(148, 163, 184),
                                    "Sin snapshots todavía.",
                                );
                            }
                            for s in &self.snapshots {
                                let selected = self.selected_snapshot_id.as_deref() == Some(&s.id);
                                let is_partial = s.tags.iter().any(|t| t == "partial");
                                let label = format!(
                                    "{}{}\n{} · {} arch · {}",
                                    format_timestamp_local(&s.time),
                                    if is_partial { " [Parcial]" } else { "" },
                                    s.short_id,
                                    s.total_files.unwrap_or(0),
                                    format_bytes(s.total_bytes.unwrap_or(0))
                                );
                                if ui.selectable_label(selected, label).clicked() && !selected {
                                    snap_clicked = Some(s.id.clone());
                                }
                            }
                        });

                    if let (Some(sid), Some(rid)) = (snap_clicked, self.explorer_repo_id.clone()) {
                        self.selected_snapshot_id = Some(sid.clone());
                        self.selected_file_path = None;
                        self.preview = None;
                        self.preview_texture = None;
                        self.files.clear();
                        self.filtered_indices.clear();
                        self.loading_files = true;
                        let _ = self.worker.tx.send(WorkRequest::LoadFiles {
                            repo_id: rid,
                            snapshot_id: sid,
                        });
                    }
                },
            );

            ui.separator();

            // Pane 2: Search + Virtualized File List (120 FPS even with 100k+ files!)
            ui.allocate_ui_with_layout(
                egui::vec2(mid_w, avail.y - 8.0),
                egui::Layout::top_down(egui::Align::LEFT),
                |ui| {
                    ui.horizontal(|ui| {
                        let resp = ui.add(
                            egui::TextEdit::singleline(&mut self.search_query)
                                .hint_text("Buscar archivo (doble clic para abrir sin extraer)...")
                                .desired_width((mid_w - 90.0).max(120.0)),
                        );
                        if resp.changed() {
                            self.rebuild_file_filter();
                        }
                        if self.loading_files {
                            ui.spinner();
                        } else {
                            ui.colored_label(
                                egui::Color32::from_rgb(148, 163, 184),
                                format!("{}", self.filtered_indices.len()),
                            );
                        }
                    });
                    ui.separator();

                    let row_h = 22.0;
                    let total_rows = self.filtered_indices.len();
                    let mut preview_req: Option<String> = None;
                    let mut open_req: Option<String> = None;
                    let mut select_dir_req: Option<String> = None;

                    egui::ScrollArea::vertical()
                        .id_salt("file_list_virtual")
                        .show_rows(ui, row_h, total_rows, |ui, range| {
                            for idx in range {
                                let entry = &self.files[self.filtered_indices[idx]];
                                let is_sel =
                                    self.selected_file_path.as_deref() == Some(entry.path.as_str());
                                let icon = if entry.is_dir { "[DIR]" } else { "     " };
                                let size_str = if entry.is_dir {
                                    String::new()
                                } else {
                                    format!("  ({})", format_bytes(entry.size))
                                };
                                let txt = egui::RichText::new(format!(
                                    "{icon} {}{size_str}",
                                    entry.path
                                ))
                                .monospace()
                                .size(12.0);
                                let resp = ui.selectable_label(is_sel, txt);
                                if resp.double_clicked() && !entry.is_dir {
                                    open_req = Some(entry.path.clone());
                                } else if resp.clicked() {
                                    if entry.is_dir {
                                        select_dir_req = Some(entry.path.clone());
                                    } else {
                                        preview_req = Some(entry.path.clone());
                                    }
                                }
                            }
                        });

                    if let Some(dir) = select_dir_req {
                        self.selected_file_path = Some(dir);
                        self.preview = None;
                        self.preview_texture = None;
                    }
                    if let (Some(fp), Some(rid), Some(sid)) = (
                        preview_req,
                        self.explorer_repo_id.clone(),
                        self.selected_snapshot_id.clone(),
                    ) {
                        self.selected_file_path = Some(fp.clone());
                        self.loading_preview = true;
                        self.preview = None;
                        self.preview_texture = None;
                        let _ = self.worker.tx.send(WorkRequest::PreviewFile {
                            repo_id: rid,
                            snapshot_id: sid,
                            file_path: fp,
                        });
                    }
                    if let (Some(fp), Some(rid), Some(sid)) = (
                        open_req,
                        self.explorer_repo_id.clone(),
                        self.selected_snapshot_id.clone(),
                    ) {
                        self.selected_file_path = Some(fp.clone());
                        self.busy_explorer_op = true;
                        let _ = self.worker.tx.send(WorkRequest::OpenFile {
                            repo_id: rid,
                            snapshot_id: sid,
                            file_path: fp,
                        });
                    }
                },
            );

            ui.separator();

            // Pane 3: Zero-extract In-Memory Preview
            ui.allocate_ui_with_layout(
                egui::vec2(right_w, avail.y - 8.0),
                egui::Layout::top_down(egui::Align::LEFT),
                |ui| {
                    ui.horizontal(|ui| {
                        ui.strong("Vista previa en memoria");
                        if self.loading_preview {
                            ui.spinner();
                        } else if let Some(ref p) = self.preview {
                            status_pill(
                                ui,
                                &format_duration_ms(p.duration_ms),
                                egui::Color32::from_rgb(96, 165, 250),
                            );
                        }
                    });
                    ui.separator();

                    if let Some(ref p) = self.preview {
                        ui.label(egui::RichText::new(&p.path).monospace().small());
                        ui.colored_label(
                            egui::Color32::from_rgb(148, 163, 184),
                            format!(
                                "Tamaño: {} · 0 escrituras en disco",
                                format_bytes(p.total_size)
                            ),
                        );
                        ui.add_space(6.0);

                        match &p.content {
                            PreviewContent::Text { text, truncated } => {
                                if *truncated {
                                    ui.colored_label(
                                        egui::Color32::from_rgb(251, 191, 36),
                                        "Vista truncada a los primeros 128 KiB",
                                    );
                                }
                                egui::ScrollArea::both()
                                    .id_salt("preview_text")
                                    .show(ui, |ui| {
                                        ui.add(
                                            egui::Label::new(
                                                egui::RichText::new(text).monospace().size(11.5),
                                            )
                                            .selectable(true),
                                        );
                                    });
                            }
                            PreviewContent::Image { .. } => {
                                if let Some(ref tex) = self.preview_texture {
                                    let max_w = (right_w - 16.0).max(120.0);
                                    let size = tex.size_vec2();
                                    let scale = (max_w / size.x).min(360.0 / size.y).min(1.0);
                                    ui.image((tex.id(), size * scale));
                                }
                            }
                            PreviewContent::Binary => {
                                ui.add_space(12.0);
                                ui.label("Archivo binario. Hacé doble clic o presioná \"Abrir archivo\" para abrirlo con su programa asociado.");
                            }
                        }
                    } else if !self.loading_preview {
                        ui.colored_label(
                            egui::Color32::from_rgb(148, 163, 184),
                            "Hacé clic en un archivo para verlo en memoria sin escribir en disco, o doble clic para abrirlo con su aplicación asociada.",
                        );
                    }
                },
            );
        });
    }

    fn render_destinations_tab(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label(
                egui::RichText::new(
                    "Cada destino mantiene un repositorio deduplicado compartido entre tus tareas.",
                )
                .color(egui::Color32::from_rgb(148, 163, 184)),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui.button("+ Nuevo destino").clicked() {
                    self.add_repo_dialog.open_fresh(false);
                }
            });
        });
        ui.add_space(10.0);

        if self.repos.is_empty() {
            egui::Frame::group(ui.style())
                .inner_margin(28.0)
                .show(ui, |ui| {
                    ui.vertical_centered(|ui| {
                        ui.heading("Todavía no hay destinos de almacenamiento");
                        ui.add_space(6.0);
                        ui.label(
                            "Agregá un disco local/USB, una carpeta compartida en red (SMB) o una unidad sincronizada en la nube.",
                        );
                        ui.add_space(12.0);
                        if ui.button("+ Agregar primer destino").clicked() {
                            self.add_repo_dialog.open_fresh(false);
                        }
                    });
                });
            return;
        }

        let mut check_req: Option<(String, String)> = None;
        let mut del_req: Option<(String, String)> = None;

        egui::ScrollArea::vertical().show(ui, |ui| {
            for r in &self.repos {
                let checking = self.checking_repo_ids.contains(&r.id);
                egui::Frame::group(ui.style())
                    .inner_margin(12.0)
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.strong(egui::RichText::new(&r.name).size(15.0));
                            status_pill(
                                ui,
                                &format!("AES-256 + zstd:{}", r.zstd_level),
                                egui::Color32::from_rgb(74, 222, 128),
                            );
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                if ui.button("Quitar").clicked() {
                                    del_req = Some((r.id.clone(), r.name.clone()));
                                }
                                if ui
                                    .add_enabled(!checking, egui::Button::new("Verificar"))
                                    .clicked()
                                {
                                    check_req = Some((r.id.clone(), r.name.clone()));
                                }
                                if checking {
                                    ui.spinner();
                                }
                            });
                        });
                        ui.monospace(&r.path);
                        let min_free = r
                            .min_free_bytes
                            .map(format_bytes)
                            .unwrap_or_else(|| "Sin límite".into());
                        ui.colored_label(
                            egui::Color32::from_rgb(148, 163, 184),
                            format!(
                                "Espacio libre mínimo: {min_free}  ·  Creado: {}",
                                format_timestamp_local(&r.created_at)
                            ),
                        );
                    });
                ui.add_space(6.0);
            }
        });

        if let Some((rid, rname)) = check_req {
            self.checking_repo_ids.insert(rid.clone());
            let _ = self.worker.tx.send(WorkRequest::CheckRepository {
                repo_id: rid,
                repo_name: rname,
                read_data: false,
            });
        }
        if let Some((rid, rname)) = del_req {
            if let Ok(store) = open_default_store() {
                let _ = store.delete_repository(&rid);
                self.reload_from_db();
                self.notify(format!("Destino \"{rname}\" quitado (archivos en disco intactos)"), false);
            }
        }
    }

    fn render_runs_tab(&mut self, ui: &mut egui::Ui) {
        ui.horizontal(|ui| {
            ui.label(
                egui::RichText::new(format!(
                    "Últimas {} ejecuciones registradas en SQLite",
                    self.runs.len()
                ))
                .color(egui::Color32::from_rgb(148, 163, 184)),
            );
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if ui.button("Actualizar").clicked() {
                    self.reload_from_db();
                }
                if ui.button("Exportar configuración (sin claves)").clicked() {
                    if let Some(dest) = rfd::FileDialog::new()
                        .set_file_name("aonibackup-config.json")
                        .add_filter("JSON", &["json"])
                        .save_file()
                    {
                        match open_default_store().and_then(|s| s.export_config()) {
                            Ok(bundle) => {
                                if let Ok(json) = serde_json::to_string_pretty(&bundle) {
                                    if std::fs::write(&dest, json).is_ok() {
                                        self.notify(
                                            format!(
                                                "Configuración exportada (SHA-256: {}...) sin secretos",
                                                &bundle.sha256[..12.min(bundle.sha256.len())]
                                            ),
                                            false,
                                        );
                                    }
                                }
                            }
                            Err(e) => self.notify(format!("Error al exportar: {e}"), true),
                        }
                    }
                }
            });
        });
        ui.add_space(10.0);

        if self.runs.is_empty() {
            egui::Frame::group(ui.style())
                .inner_margin(28.0)
                .show(ui, |ui| {
                    ui.vertical_centered(|ui| {
                        ui.heading("Sin historial todavía");
                        ui.label("Cuando ejecutes una tarea, acá vas a ver el detalle por destino y los logs completos.");
                    });
                });
            return;
        }

        let mut toggle_run: Option<String> = None;

        egui::ScrollArea::vertical().show(ui, |ui| {
            for run in &self.runs {
                let col = match run.status {
                    RunStatus::Success => egui::Color32::from_rgb(74, 222, 128),
                    RunStatus::Partial => egui::Color32::from_rgb(251, 191, 36),
                    RunStatus::Failed => egui::Color32::from_rgb(248, 113, 113),
                    _ => egui::Color32::from_rgb(96, 165, 250),
                };
                egui::Frame::group(ui.style())
                    .inner_margin(10.0)
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.strong(&run.task_name);
                            status_pill(ui, run.status.as_str(), col);
                            ui.colored_label(
                                egui::Color32::from_rgb(148, 163, 184),
                                format_timestamp_local(&run.started_at),
                            );
                            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                                let expanded = self.expanded_run_id.as_deref() == Some(&run.id);
                                if ui
                                    .button(if expanded { "Ocultar logs" } else { "Ver logs" })
                                    .clicked()
                                {
                                    toggle_run = Some(run.id.clone());
                                }
                            });
                        });

                        for d in &run.destination_results {
                            ui.horizontal_wrapped(|ui| {
                                ui.strong(format!("  • {}", d.repository_name));
                                if let Some(ref err) = d.error_message {
                                    ui.colored_label(egui::Color32::from_rgb(248, 113, 113), err);
                                } else {
                                    ui.colored_label(
                                        egui::Color32::from_rgb(148, 163, 184),
                                        format!(
                                            "Nuevos/Modif/Sin cambios: {}/{}/{} · Escrito: {} · {}{}",
                                            d.files_new,
                                            d.files_changed,
                                            d.files_unmodified,
                                            format_bytes(d.data_added_packed_bytes),
                                            format_duration_ms(d.duration_ms as f64),
                                            if d.pruned_snapshots > 0 {
                                                format!(" · Purgados: {}", d.pruned_snapshots)
                                            } else {
                                                String::new()
                                            }
                                        ),
                                    );
                                }
                            });
                        }

                        if self.expanded_run_id.as_deref() == Some(&run.id) {
                            ui.separator();
                            if let Some(logs) = self.run_logs.get(&run.id) {
                                egui::ScrollArea::vertical()
                                    .max_height(200.0)
                                    .id_salt(format!("logs_{}", run.id))
                                    .show(ui, |ui| {
                                        for l in logs {
                                            ui.label(
                                                egui::RichText::new(format!(
                                                    "[{}] {:5} {}",
                                                    format_timestamp_local(&l.timestamp),
                                                    l.level,
                                                    l.message
                                                ))
                                                .monospace()
                                                .size(11.5),
                                            );
                                        }
                                    });
                            } else {
                                ui.spinner();
                            }
                        }
                    });
                ui.add_space(6.0);
            }
        });

        if let Some(rid) = toggle_run {
            if self.expanded_run_id.as_deref() == Some(&rid) {
                self.expanded_run_id = None;
            } else {
                self.expanded_run_id = Some(rid.clone());
                let _ = self.worker.tx.send(WorkRequest::LoadRunLogs { run_id: rid });
            }
        }
    }

    fn render_add_repo_modal(&mut self, ctx: &egui::Context) {
        if !self.add_repo_dialog.open {
            return;
        }

        let mut submit = false;
        let mut close = false;

        egui::Window::new("Nuevo destino de almacenamiento")
            .collapsible(false)
            .resizable(false)
            .default_width(520.0)
            .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
            .show(ctx, |ui| {
                ui.strong("Tipo de almacenamiento");
                ui.horizontal(|ui| {
                    for kind in [
                        StorageKind::Local,
                        StorageKind::Network,
                        StorageKind::CloudMounted,
                    ] {
                        ui.selectable_value(&mut self.add_repo_dialog.kind, kind, kind.label());
                    }
                });
                ui.colored_label(
                    egui::Color32::from_rgb(148, 163, 184),
                    self.add_repo_dialog.kind.hint(),
                );

                ui.add_space(8.0);
                ui.strong("Ubicación");
                ui.horizontal(|ui| {
                    ui.add(
                        egui::TextEdit::singleline(&mut self.add_repo_dialog.path)
                            .hint_text(self.add_repo_dialog.kind.path_hint())
                            .desired_width(360.0),
                    );
                    if ui.button("Elegir carpeta...").clicked() {
                        if let Some(folder) = rfd::FileDialog::new()
                            .set_title("Elegir carpeta destino del almacenamiento")
                            .pick_folder()
                        {
                            let s = folder.to_string_lossy().to_string();
                            if self.add_repo_dialog.name.trim().is_empty() {
                                if let Some(fname) = folder.file_name().and_then(|x| x.to_str()) {
                                    self.add_repo_dialog.name = fname.to_string();
                                }
                            }
                            self.add_repo_dialog.path = s;
                        }
                    }
                });

                ui.add_space(6.0);
                ui.horizontal(|ui| {
                    ui.label("Nombre:");
                    ui.add(
                        egui::TextEdit::singleline(&mut self.add_repo_dialog.name)
                            .hint_text("Ej: Disco externo, Servidor LAN, Nube...")
                            .desired_width(360.0),
                    );
                });

                ui.add_space(6.0);
                ui.horizontal(|ui| {
                    ui.label("Compresión zstd (1–22):");
                    ui.add(egui::DragValue::new(&mut self.add_repo_dialog.zstd_level).range(1..=22));
                    ui.add_space(12.0);
                    ui.label("Espacio libre mín (MiB):");
                    ui.add(egui::DragValue::new(&mut self.add_repo_dialog.min_free_mib).range(0..=1_000_000));
                });

                ui.add_space(6.0);
                ui.label("Recovery Key existente (opcional — solo para conectar un backup ya creado):");
                ui.add(
                    egui::TextEdit::singleline(&mut self.add_repo_dialog.recovery_key)
                        .hint_text("Dejar vacío para generar una clave nueva automáticamente")
                        .desired_width(f32::INFINITY),
                );

                ui.separator();
                ui.horizontal(|ui| {
                    if ui.button("Cancelar").clicked() {
                        close = true;
                    }
                    if ui
                        .add_enabled(
                            !self.add_repo_dialog.saving,
                            egui::Button::new("Inicializar y guardar"),
                        )
                        .clicked()
                    {
                        submit = true;
                    }
                    if self.add_repo_dialog.saving {
                        ui.spinner();
                    }
                });
            });

        if close {
            self.add_repo_dialog.open = false;
        }
        if submit {
            let name = self.add_repo_dialog.name.trim().to_string();
            let path = self.add_repo_dialog.path.trim().to_string();
            if name.is_empty() || path.is_empty() {
                self.notify("Completá el nombre y la ubicación del destino.", true);
                return;
            }
            self.add_repo_dialog.saving = true;
            let key = self.add_repo_dialog.recovery_key.trim().to_string();
            let _ = self.worker.tx.send(WorkRequest::AddRepository {
                name,
                path,
                zstd_level: self.add_repo_dialog.zstd_level,
                min_free_mib: if self.add_repo_dialog.min_free_mib > 0 {
                    Some(self.add_repo_dialog.min_free_mib)
                } else {
                    None
                },
                recovery_key: if key.is_empty() { None } else { Some(key) },
                auto_select_in_task: self.add_repo_dialog.auto_select_in_task,
            });
        }
    }

    fn render_recovery_key_popup(&mut self, ctx: &egui::Context) {
        let Some((repo_name, key)) = self.recovery_key_popup.clone() else {
            return;
        };
        let mut dismiss = false;
        egui::Window::new("Guardá tu Recovery Key")
            .collapsible(false)
            .resizable(false)
            .default_width(520.0)
            .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
            .show(ctx, |ui| {
                ui.label(format!(
                    "El destino \"{repo_name}\" quedó cifrado con AES-256 y su clave se guardó en el administrador de credenciales del sistema para uso automático."
                ));
                ui.add_space(6.0);
                ui.colored_label(
                    egui::Color32::from_rgb(253, 230, 138),
                    "Copiá esta clave en un lugar seguro para recuperar tus backups en otro equipo:",
                );
                ui.add_space(6.0);
                egui::Frame::group(ui.style()).inner_margin(10.0).show(ui, |ui| {
                    ui.add(
                        egui::Label::new(
                            egui::RichText::new(&key)
                                .monospace()
                                .color(egui::Color32::from_rgb(253, 230, 138)),
                        )
                        .selectable(true),
                    );
                });
                ui.add_space(10.0);
                ui.horizontal(|ui| {
                    if ui.button("Copiar clave").clicked() {
                        ctx.copy_text(key.clone());
                        self.notify("Recovery Key copiada al portapapeles", false);
                    }
                    if ui.button("Continuar").clicked() {
                        dismiss = true;
                    }
                });
            });
        if dismiss {
            self.recovery_key_popup = None;
        }
    }
}

impl eframe::App for AoniApp {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        let ctx = ui.ctx().clone();
        // Intercept window close -> hide to System Tray so scheduled backups keep running.
        if ctx.input(|i| i.viewport().close_requested()) && !self.allow_exit && self.tray.is_some() {
            ctx.send_viewport_cmd(egui::ViewportCommand::CancelClose);
            ctx.send_viewport_cmd(egui::ViewportCommand::Visible(false));
        }

        self.poll_tray_events(&ctx);
        self.poll_worker_responses(&ctx);

        // Expire non-error status banners after 6 seconds
        if let Some(ref b) = self.banner {
            if !b.is_error && b.created.elapsed() > Duration::from_secs(6) {
                self.banner = None;
            }
        }

        // Top navigation bar
        egui::Panel::top("top_nav").show(ui, |ui| {
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                ui.strong(
                    egui::RichText::new("AoniBackup")
                        .size(16.5)
                        .color(egui::Color32::from_rgb(147, 197, 253)),
                );
                ui.separator();

                let prev_tab = self.tab;
                ui.selectable_value(&mut self.tab, Tab::Tasks, "Tareas");
                ui.selectable_value(&mut self.tab, Tab::Explorer, "Explorador");
                ui.selectable_value(&mut self.tab, Tab::Destinations, "Destinos");
                ui.selectable_value(&mut self.tab, Tab::Runs, "Historial y Logs");

                if self.tab == Tab::Explorer && prev_tab != Tab::Explorer {
                    if let Some(rid) = self.explorer_repo_id.clone() {
                        if self.snapshots.is_empty() && !self.loading_snapshots {
                            self.trigger_load_snapshots(rid, false);
                        }
                    }
                }

                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if !self.active_task_ids.is_empty() {
                        ui.spinner();
                        ui.colored_label(
                            egui::Color32::from_rgb(96, 165, 250),
                            format!("{} backup(s) en curso", self.active_task_ids.len()),
                        );
                    } else {
                        ui.colored_label(
                            egui::Color32::from_rgb(148, 163, 184),
                            "Motor Rust + zstd · MIT",
                        );
                    }
                });
            });
            ui.add_space(4.0);
        });

        // Bottom status bar
        egui::Panel::bottom("status_bar").show(ui, |ui| {
            ui.horizontal(|ui| {
                if let Some(ref b) = self.banner {
                    let col = if b.is_error {
                        egui::Color32::from_rgb(248, 113, 113)
                    } else {
                        egui::Color32::from_rgb(134, 239, 172)
                    };
                    ui.colored_label(col, &b.text);
                } else {
                    ui.colored_label(
                        egui::Color32::from_rgb(148, 163, 184),
                        "Planificador activo · Cerrar la ventana minimiza a la bandeja del sistema",
                    );
                }

                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let mut auto = self.autostart;
                    if ui.checkbox(&mut auto, "Iniciar con Windows").changed() {
                        match set_autostart(auto) {
                            Ok(v) => {
                                self.autostart = v;
                                self.notify(
                                    if v {
                                        "Inicio automático con Windows activado"
                                    } else {
                                        "Inicio automático desactivado"
                                    },
                                    false,
                                );
                            }
                            Err(e) => self.notify(format!("Error autostart: {e}"), true),
                        }
                    }
                });
            });
        });

        // Main content area
        egui::CentralPanel::default().show(ui, |ui| match self.tab {
            Tab::Tasks => self.render_tasks_tab(ui),
            Tab::Explorer => self.render_explorer_tab(ui),
            Tab::Destinations => self.render_destinations_tab(ui),
            Tab::Runs => self.render_runs_tab(ui),
        });

        // Modals
        let mut task_err: Option<String> = None;
        match render_task_modal(&ctx, &mut self.task_dialog, &self.repos, &mut task_err) {
            TaskModalAction::None => {}
            TaskModalAction::OpenNewRepoInline => {
                self.add_repo_dialog.open_fresh(true);
            }
            TaskModalAction::Save(task) => match open_default_store().and_then(|s| s.upsert_task(&task)) {
                Ok(()) => {
                    self.reload_from_db();
                    self.notify(format!("Tarea \"{}\" guardada", task.name), false);
                }
                Err(e) => self.notify(format!("Error al guardar tarea: {e}"), true),
            },
        }
        if let Some(err) = task_err {
            self.notify(err, true);
        }

        self.render_add_repo_modal(&ctx);
        self.render_recovery_key_popup(&ctx);

        // Keep tray events responsive even when idle or hidden
        ctx.request_repaint_after(Duration::from_millis(250));
    }
}

fn status_pill(ui: &mut egui::Ui, label: &str, color: egui::Color32) {
    egui::Frame::NONE
        .fill(color.linear_multiply(0.16))
        .stroke(egui::Stroke::new(1.0, color.linear_multiply(0.45)))
        .corner_radius(10.0)
        .inner_margin(egui::Margin::symmetric(7, 2))
        .show(ui, |ui| {
            ui.label(egui::RichText::new(label).small().color(color).strong());
        });
}

fn apply_visuals(ctx: &egui::Context) {
    let mut visuals = egui::Visuals::dark();
    visuals.panel_fill = egui::Color32::from_rgb(13, 19, 33);
    visuals.window_fill = egui::Color32::from_rgb(17, 24, 39);
    visuals.extreme_bg_color = egui::Color32::from_rgb(10, 15, 28);
    visuals.selection.bg_fill = egui::Color32::from_rgb(37, 99, 235);
    ctx.set_visuals_of(egui::Theme::Dark, visuals);

    let mut style = (*ctx.style_of(egui::Theme::Dark)).clone();
    style.spacing.item_spacing = egui::vec2(8.0, 6.0);
    style.spacing.button_padding = egui::vec2(10.0, 5.0);
    ctx.set_style_of(egui::Theme::Dark, style);
    ctx.set_theme(egui::Theme::Dark);
}

fn main() -> eframe::Result<()> {
    let start_minimized = std::env::args().any(|a| a == "--minimized");
    let icon = egui::IconData {
        rgba: generate_icon_rgba(64),
        width: 64,
        height: 64,
    };

    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title("AoniBackup")
            .with_inner_size([1140.0, 740.0])
            .with_min_inner_size([860.0, 560.0])
            .with_visible(!start_minimized)
            .with_icon(icon),
        ..Default::default()
    };

    eframe::run_native(
        "AoniBackup",
        options,
        Box::new(|cc| Ok(Box::new(AoniApp::new(cc)))),
    )
}
