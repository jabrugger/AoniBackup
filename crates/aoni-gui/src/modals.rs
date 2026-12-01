use aoni_core::{HookConfig, RepositoryConfig, RetentionPolicy, ScheduleConfig, TaskConfig};
use eframe::egui;
use jiff::Timestamp;

use crate::format::WEEKDAYS;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StorageKind {
    Local,
    Network,
    CloudMounted,
}

impl StorageKind {
    pub fn label(self) -> &'static str {
        match self {
            Self::Local => "Disco local / USB",
            Self::Network => "Red local (SMB / UNC)",
            Self::CloudMounted => "Unidad o carpeta en la nube",
        }
    }

    pub fn hint(self) -> &'static str {
        match self {
            Self::Local => "Disco interno, disco externo USB o partición local.",
            Self::Network => "Carpeta compartida en otro equipo o NAS de tu red.",
            Self::CloudMounted => {
                "Cualquier almacenamiento en la nube montado o sincronizado como carpeta/unidad local."
            }
        }
    }

    pub fn path_hint(self) -> &'static str {
        match self {
            Self::Local => r"Ej: D:\Backups\AoniBackup",
            Self::Network => r"Ej: \\servidor\backups\AoniBackup",
            Self::CloudMounted => r"Ej: C:\Users\...\Nube\AoniBackup o unidad montada",
        }
    }
}

pub struct AddRepoDialog {
    pub open: bool,
    pub auto_select_in_task: bool,
    pub kind: StorageKind,
    pub name: String,
    pub path: String,
    pub zstd_level: i32,
    pub min_free_mib: u64,
    pub recovery_key: String,
    pub saving: bool,
}

impl Default for AddRepoDialog {
    fn default() -> Self {
        Self {
            open: false,
            auto_select_in_task: false,
            kind: StorageKind::Local,
            name: String::new(),
            path: String::new(),
            zstd_level: 3,
            min_free_mib: 512,
            recovery_key: String::new(),
            saving: false,
        }
    }
}

impl AddRepoDialog {
    pub fn open_fresh(&mut self, auto_select_in_task: bool) {
        *self = Self {
            open: true,
            auto_select_in_task,
            ..Self::default()
        };
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SchedKindUi {
    Daily,
    Weekly,
    Interval,
    Manual,
}

pub struct TaskEditorDialog {
    pub open: bool,
    pub editing_id: Option<String>,
    pub existing_created_at: Option<String>,
    pub existing_pre_hooks: Vec<HookConfig>,
    pub existing_post_hooks: Vec<HookConfig>,
    pub name: String,
    pub enabled: bool,
    pub sources: Vec<String>,
    pub new_source_input: String,
    pub selected_repo_ids: Vec<String>,
    pub sched_kind: SchedKindUi,
    pub hour: u8,
    pub minute: u8,
    pub weekdays: [bool; 7],
    pub interval_minutes: u32,
    pub daily_days: u32,
    pub monthly_keep: u32,
    pub excludes_text: String,
    pub show_advanced: bool,
}

impl Default for TaskEditorDialog {
    fn default() -> Self {
        Self {
            open: false,
            editing_id: None,
            existing_created_at: None,
            existing_pre_hooks: Vec::new(),
            existing_post_hooks: Vec::new(),
            name: String::new(),
            enabled: true,
            sources: Vec::new(),
            new_source_input: String::new(),
            selected_repo_ids: Vec::new(),
            sched_kind: SchedKindUi::Daily,
            hour: 18,
            minute: 0,
            weekdays: [true, true, true, true, true, false, false],
            interval_minutes: 60,
            daily_days: 35,
            monthly_keep: 6,
            excludes_text: String::new(),
            show_advanced: false,
        }
    }
}

impl TaskEditorDialog {
    pub fn open_new(&mut self, repos: &[RepositoryConfig]) {
        *self = Self {
            open: true,
            selected_repo_ids: repos.iter().map(|r| r.id.clone()).collect(),
            ..Self::default()
        };
    }

    pub fn open_edit(&mut self, t: &TaskConfig) {
        let mut weekdays = [false; 7];
        let (sched_kind, hour, minute, interval_minutes) = match &t.schedule {
            ScheduleConfig::Manual => (SchedKindUi::Manual, 18, 0, 60),
            ScheduleConfig::Daily { hour, minute } => (SchedKindUi::Daily, *hour, *minute, 60),
            ScheduleConfig::Weekly { days, hour, minute } => {
                for &d in days {
                    if (1..=7).contains(&d) {
                        weekdays[(d - 1) as usize] = true;
                    }
                }
                (SchedKindUi::Weekly, *hour, *minute, 60)
            }
            ScheduleConfig::Interval { minutes } => (SchedKindUi::Interval, 18, 0, *minutes),
        };

        *self = Self {
            open: true,
            editing_id: Some(t.id.clone()),
            existing_created_at: Some(t.created_at.clone()),
            existing_pre_hooks: t.pre_hooks.clone(),
            existing_post_hooks: t.post_hooks.clone(),
            name: t.name.clone(),
            enabled: t.enabled,
            sources: t.sources.clone(),
            new_source_input: String::new(),
            selected_repo_ids: t.repository_ids.clone(),
            sched_kind,
            hour,
            minute,
            weekdays,
            interval_minutes,
            daily_days: t.retention.daily_min_days,
            monthly_keep: t.retention.monthly_distinct_keep,
            excludes_text: t.excludes.join("\n"),
            show_advanced: !t.excludes.is_empty(),
        };
    }

    pub fn build_task(&self) -> Result<TaskConfig, String> {
        let name = self.name.trim();
        if name.is_empty() {
            return Err("Ingresá un nombre para la tarea.".into());
        }
        if self.sources.is_empty() {
            return Err("Agregá al menos una carpeta de origen.".into());
        }
        if self.selected_repo_ids.is_empty() {
            return Err("Elegí o creá al menos un destino de almacenamiento.".into());
        }

        let schedule = match self.sched_kind {
            SchedKindUi::Manual => ScheduleConfig::Manual,
            SchedKindUi::Daily => ScheduleConfig::Daily {
                hour: self.hour.min(23),
                minute: self.minute.min(59),
            },
            SchedKindUi::Weekly => {
                let days: Vec<u8> = (0..7)
                    .filter(|&i| self.weekdays[i])
                    .map(|i| (i + 1) as u8)
                    .collect();
                if days.is_empty() {
                    return Err("Elegí al menos un día de la semana.".into());
                }
                ScheduleConfig::Weekly {
                    days,
                    hour: self.hour.min(23),
                    minute: self.minute.min(59),
                }
            }
            SchedKindUi::Interval => ScheduleConfig::Interval {
                minutes: self.interval_minutes.max(5),
            },
        };

        let now = Timestamp::now().to_string();
        let id = self
            .editing_id
            .clone()
            .unwrap_or_else(|| uuid::Uuid::new_v4().to_string());
        let created_at = self.existing_created_at.clone().unwrap_or_else(|| now.clone());

        Ok(TaskConfig {
            id,
            name: name.to_string(),
            enabled: self.enabled,
            sources: self.sources.clone(),
            excludes: self
                .excludes_text
                .lines()
                .map(|l| l.trim().to_string())
                .filter(|l| !l.is_empty())
                .collect(),
            follow_symlinks: false,
            use_vss: false,
            repository_ids: self.selected_repo_ids.clone(),
            schedule,
            retention: RetentionPolicy {
                daily_min_days: self.daily_days.max(1),
                monthly_distinct_keep: self.monthly_keep,
                auto_prune: true,
            },
            pre_hooks: self.existing_pre_hooks.clone(),
            post_hooks: self.existing_post_hooks.clone(),
            created_at,
            updated_at: now,
        })
    }
}

pub enum TaskModalAction {
    None,
    Save(TaskConfig),
    OpenNewRepoInline,
}

pub fn render_task_modal(
    ctx: &egui::Context,
    dlg: &mut TaskEditorDialog,
    repos: &[RepositoryConfig],
    on_error: &mut Option<String>,
) -> TaskModalAction {
    if !dlg.open {
        return TaskModalAction::None;
    }

    let mut action = TaskModalAction::None;
    let title = if dlg.editing_id.is_some() {
        format!("Editar tarea: {}", dlg.name)
    } else {
        "Nueva tarea de backup".to_string()
    };

    egui::Window::new(title)
        .collapsible(false)
        .resizable(true)
        .default_width(580.0)
        .anchor(egui::Align2::CENTER_CENTER, [0.0, 0.0])
        .show(ctx, |ui| {
            egui::ScrollArea::vertical().max_height(540.0).show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label("Nombre:");
                    ui.add(
                        egui::TextEdit::singleline(&mut dlg.name)
                            .hint_text("Ej: Documentos, Proyectos, Trabajo...")
                            .desired_width(340.0),
                    );
                    ui.checkbox(&mut dlg.enabled, "Activa");
                });

                ui.add_space(8.0);
                ui.strong("Qué respaldar (carpetas locales o rutas \\\\servidor\\carpeta)");
                ui.horizontal(|ui| {
                    ui.add(
                        egui::TextEdit::singleline(&mut dlg.new_source_input)
                            .hint_text(r"Ej: C:\Proyectos o \\servidor\carpeta")
                            .desired_width(320.0),
                    );
                    if ui.button("Agregar").clicked() {
                        let s = dlg.new_source_input.trim().to_string();
                        if !s.is_empty() && !dlg.sources.contains(&s) {
                            dlg.sources.push(s);
                            dlg.new_source_input.clear();
                        }
                    }
                    if ui.button("Elegir carpeta...").clicked() {
                        if let Some(folder) = rfd::FileDialog::new()
                            .set_title("Elegir carpeta de origen a respaldar")
                            .pick_folder()
                        {
                            let s = folder.to_string_lossy().to_string();
                            if !dlg.sources.contains(&s) {
                                dlg.sources.push(s);
                            }
                        }
                    }
                });

                let mut remove_src = None;
                for (i, src) in dlg.sources.iter().enumerate() {
                    ui.horizontal(|ui| {
                        ui.monospace(src);
                        if ui.small_button("Quitar").clicked() {
                            remove_src = Some(i);
                        }
                    });
                }
                if let Some(i) = remove_src {
                    dlg.sources.remove(i);
                }

                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.strong("Dónde guardar (uno o varios destinos simultáneos)");
                    if ui.button("+ Nuevo destino").clicked() {
                        action = TaskModalAction::OpenNewRepoInline;
                    }
                });

                if repos.is_empty() {
                    ui.horizontal(|ui| {
                        ui.colored_label(
                            egui::Color32::from_rgb(148, 163, 184),
                            "Todavía no hay destinos configurados.",
                        );
                        if ui.button("+ Agregar destino ahora").clicked() {
                            action = TaskModalAction::OpenNewRepoInline;
                        }
                    });
                } else {
                    for r in repos {
                        let mut checked = dlg.selected_repo_ids.contains(&r.id);
                        if ui
                            .checkbox(&mut checked, format!("{}  ({})", r.name, r.path))
                            .changed()
                        {
                            if checked {
                                dlg.selected_repo_ids.push(r.id.clone());
                            } else {
                                dlg.selected_repo_ids.retain(|x| x != &r.id);
                            }
                        }
                    }
                }

                ui.add_space(8.0);
                ui.strong("Programación");
                ui.horizontal(|ui| {
                    ui.selectable_value(&mut dlg.sched_kind, SchedKindUi::Daily, "Diario");
                    ui.selectable_value(&mut dlg.sched_kind, SchedKindUi::Weekly, "Semanal");
                    ui.selectable_value(&mut dlg.sched_kind, SchedKindUi::Interval, "Intervalo");
                    ui.selectable_value(&mut dlg.sched_kind, SchedKindUi::Manual, "Manual");
                });

                match dlg.sched_kind {
                    SchedKindUi::Daily | SchedKindUi::Weekly => {
                        if dlg.sched_kind == SchedKindUi::Weekly {
                            ui.horizontal(|ui| {
                                for (idx, (_, label)) in WEEKDAYS.iter().enumerate() {
                                    ui.toggle_value(&mut dlg.weekdays[idx], *label);
                                }
                            });
                        }
                        ui.horizontal(|ui| {
                            ui.label("Hora:");
                            ui.add(egui::DragValue::new(&mut dlg.hour).range(0..=23));
                            ui.label(":");
                            ui.add(egui::DragValue::new(&mut dlg.minute).range(0..=59));
                        });
                    }
                    SchedKindUi::Interval => {
                        ui.horizontal(|ui| {
                            ui.label("Cada");
                            ui.add(egui::DragValue::new(&mut dlg.interval_minutes).range(5..=10080));
                            ui.label("minutos");
                        });
                    }
                    SchedKindUi::Manual => {}
                }

                ui.add_space(8.0);
                ui.strong("Retención inteligente (sin duplicar meses sin cambios)");
                ui.horizontal(|ui| {
                    ui.label("Diarias mínimas (días):");
                    ui.add(egui::DragValue::new(&mut dlg.daily_days).range(1..=3650));
                    ui.add_space(12.0);
                    ui.label("Mensuales distintas:");
                    ui.add(egui::DragValue::new(&mut dlg.monthly_keep).range(0..=120));
                });

                ui.add_space(6.0);
                ui.collapsing("Opciones avanzadas (exclusiones)", |ui| {
                    ui.label("Una regla por línea (ej: *.tmp, **/Temp/**):");
                    ui.add(
                        egui::TextEdit::multiline(&mut dlg.excludes_text)
                            .code_editor()
                            .desired_rows(3)
                            .desired_width(f32::INFINITY),
                    );
                });
            });

            ui.separator();
            ui.horizontal(|ui| {
                if ui.button("Cancelar").clicked() {
                    dlg.open = false;
                }
                if ui.button("Guardar tarea").clicked() {
                    match dlg.build_task() {
                        Ok(task) => {
                            dlg.open = false;
                            action = TaskModalAction::Save(task);
                        }
                        Err(e) => *on_error = Some(e),
                    }
                }
            });
        });

    action
}
