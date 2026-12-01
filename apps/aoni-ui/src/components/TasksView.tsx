import { useState } from "react";
import {
  FolderPlus,
  Loader2,
  Pencil,
  Play,
  Plus,
  Trash2,
  ChevronDown,
  ChevronRight,
  Clock,
} from "lucide-react";
import { api } from "../api";
import {
  describeSchedule,
  formatDateTime,
  type RepositoryConfig,
  type ScheduleConfig,
  type TaskConfig,
  type TaskRunRecord,
} from "../types";
import { AddRepositoryModal } from "./AddRepositoryModal";

interface Props {
  tasks: TaskConfig[];
  repositories: RepositoryConfig[];
  runs: TaskRunRecord[];
  runningTaskIds: Set<string>;
  onRefresh: () => Promise<void>;
  onRunTask: (task: TaskConfig) => Promise<void>;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

export function TasksView({
  tasks,
  repositories,
  runs,
  runningTaskIds,
  onRefresh,
  onRunTask,
  onNotify,
}: Props) {
  const [editing, setEditing] = useState<TaskConfig | null>(null);
  const [modalOpen, setModalOpen] = useState(false);
  const [addRepoOpen, setAddRepoOpen] = useState(false);

  // Form state
  const [name, setName] = useState("");
  const [sources, setSources] = useState<string[]>([]);
  const [newSource, setNewSource] = useState("");
  const [repoIds, setRepoIds] = useState<string[]>([]);
  const [dailyDays, setDailyDays] = useState(35);
  const [monthlyKeep, setMonthlyKeep] = useState(6);
  const [scheduleKind, setScheduleKind] = useState<"manual" | "daily">("daily");
  const [schedHour, setSchedHour] = useState(18);
  const [schedMin, setSchedMin] = useState(0);
  const [excludesText, setExcludesText] = useState("");
  const [showAdvanced, setShowAdvanced] = useState(false);
  const [saving, setSaving] = useState(false);

  const openNew = () => {
    setEditing(null);
    setName("");
    setSources([]);
    setNewSource("");
    setRepoIds(repositories.map((r) => r.id));
    setDailyDays(35);
    setMonthlyKeep(6);
    setScheduleKind("daily");
    setSchedHour(18);
    setSchedMin(0);
    setExcludesText("");
    setShowAdvanced(false);
    setModalOpen(true);
  };

  const openEdit = (t: TaskConfig) => {
    setEditing(t);
    setName(t.name);
    setSources(t.sources);
    setNewSource("");
    setRepoIds(t.repository_ids);
    setDailyDays(t.retention.daily_min_days);
    setMonthlyKeep(t.retention.monthly_distinct_keep);
    if (t.schedule.kind === "daily") {
      setScheduleKind("daily");
      setSchedHour(t.schedule.hour);
      setSchedMin(t.schedule.minute);
    } else {
      setScheduleKind("manual");
    }
    setExcludesText(t.excludes.join("\n"));
    setShowAdvanced(t.excludes.length > 0);
    setModalOpen(true);
  };

  const addSourceFolder = async () => {
    const picked = await api.pickFolder("Elegir carpeta de origen a respaldar");
    if (picked && !sources.includes(picked)) {
      setSources([...sources, picked]);
    }
  };

  const addSourceManual = () => {
    const trimmed = newSource.trim();
    if (trimmed && !sources.includes(trimmed)) {
      setSources([...sources, trimmed]);
      setNewSource("");
    }
  };

  const toggleRepo = (id: string) => {
    setRepoIds((prev) => (prev.includes(id) ? prev.filter((x) => x !== id) : [...prev, id]));
  };

  const handleSave = async () => {
    if (!name.trim()) return onNotify("Ingresá un nombre para la tarea", "error");
    if (sources.length === 0) return onNotify("Agregá al menos una carpeta de origen", "error");
    if (repoIds.length === 0) {
      return onNotify("Elegí o creá al menos un destino de almacenamiento", "error");
    }

    setSaving(true);
    try {
      const schedule: ScheduleConfig =
        scheduleKind === "daily"
          ? { kind: "daily", hour: schedHour, minute: schedMin }
          : { kind: "manual" };

      await api.saveTask({
        id: editing?.id ?? null,
        name: name.trim(),
        enabled: true,
        sources,
        excludes: excludesText
          .split(/\r?\n/)
          .map((s) => s.trim())
          .filter(Boolean),
        follow_symlinks: false,
        use_vss: editing?.use_vss ?? false,
        repository_ids: repoIds,
        schedule,
        retention: {
          daily_min_days: Math.max(1, Number(dailyDays) || 35),
          monthly_distinct_keep: Math.max(0, Number(monthlyKeep) || 6),
          auto_prune: true,
        },
        pre_hooks: editing?.pre_hooks ?? [],
        post_hooks: editing?.post_hooks ?? [],
      });
      setModalOpen(false);
      await onRefresh();
      onNotify(editing ? "Tarea actualizada" : "Tarea creada", "ok");
    } catch (err) {
      onNotify(String(err), "error");
    } finally {
      setSaving(false);
    }
  };

  const handleDelete = async (task: TaskConfig) => {
    if (
      !window.confirm(
        `¿Eliminar la tarea "${task.name}"? Los snapshots ya guardados no se borran.`,
      )
    ) {
      return;
    }
    try {
      await api.deleteTask(task.id);
      await onRefresh();
      onNotify(`Tarea "${task.name}" eliminada`, "ok");
    } catch (err) {
      onNotify(String(err), "error");
    }
  };

  const repoMap = new Map(repositories.map((r) => [r.id, r]));

  return (
    <div>
      <div className="row" style={{ justifyContent: "space-between", marginBottom: 16 }}>
        <span style={{ color: "var(--muted)", fontSize: 13 }}>
          {tasks.length} tarea(s) configurada(s) · Deduplicación + Zstandard + Cifrado AES-256 activos
        </span>
        <button className="btn btn-primary" onClick={openNew}>
          <Plus size={15} /> Nueva tarea
        </button>
      </div>

      {tasks.length === 0 ? (
        <div className="empty-state">
          <FolderPlus size={36} />
          <h3>Todavía no hay tareas de backup</h3>
          <p>
            Creá tu primera tarea ahora mismo: elegí qué carpetas respaldar y dónde guardarlas (podés
            crear tus destinos dentro del mismo asistente).
          </p>
          <button className="btn btn-primary" style={{ marginTop: 12 }} onClick={openNew}>
            <Plus size={15} /> Crear primera tarea
          </button>
        </div>
      ) : (
        <div className="card-grid">
          {tasks.map((task) => {
            const isRunning = runningTaskIds.has(task.id);
            const lastRun = runs.find((r) => r.task_id === task.id);
            const statusClass =
              lastRun?.status === "success"
                ? "pill-ok"
                : lastRun?.status === "partial"
                ? "pill-warn"
                : lastRun?.status === "failed"
                ? "pill-err"
                : "";

            return (
              <div key={task.id} className="card">
                <div className="card-row">
                  <div style={{ minWidth: 0 }}>
                    <h3 className="card-title">
                      {task.name}
                      {isRunning ? (
                        <span className="pill pill-info">
                          <Loader2 size={12} className="spin" /> Respaldando...
                        </span>
                      ) : lastRun ? (
                        <span className={`pill ${statusClass}`}>{lastRun.status}</span>
                      ) : (
                        <span className="pill">Sin ejecutar</span>
                      )}
                    </h3>
                    <div className="meta-row">
                      <span>
                        <strong>Orígenes:</strong> {task.sources.join(" · ")}
                      </span>
                    </div>
                    <div className="meta-row">
                      <span>
                        <strong>Destinos:</strong>{" "}
                        {task.repository_ids
                          .map((id) => repoMap.get(id)?.name ?? id)
                          .join(", ")}
                      </span>
                      <span>
                        <Clock size={12} style={{ verticalAlign: -1 }} />{" "}
                        {describeSchedule(task.schedule)}
                      </span>
                      <span>
                        Retención: {task.retention.daily_min_days}d +{" "}
                        {task.retention.monthly_distinct_keep} mensuales distintas
                      </span>
                      {lastRun && <span>Última: {formatDateTime(lastRun.started_at)}</span>}
                    </div>
                  </div>
                  <div className="row" style={{ flexShrink: 0 }}>
                    <button
                      className="btn btn-primary btn-sm"
                      disabled={isRunning}
                      onClick={() => onRunTask(task)}
                    >
                      {isRunning ? <Loader2 size={13} className="spin" /> : <Play size={13} />}
                      Respaldar ahora
                    </button>
                    <button
                      className="btn btn-sm"
                      onClick={() => openEdit(task)}
                      disabled={isRunning}
                    >
                      <Pencil size={13} />
                    </button>
                    <button
                      className="btn btn-danger btn-sm"
                      onClick={() => handleDelete(task)}
                      disabled={isRunning}
                    >
                      <Trash2 size={13} />
                    </button>
                  </div>
                </div>
              </div>
            );
          })}
        </div>
      )}

      {modalOpen && (
        <div className="modal-backdrop">
          <div className="modal">
            <div className="modal-header">
              <h3>{editing ? `Editar tarea: ${editing.name}` : "Nueva tarea de backup"}</h3>
              <button className="btn btn-sm" onClick={() => setModalOpen(false)}>
                Cerrar
              </button>
            </div>
            <div className="modal-body">
              <div className="field">
                <label>Nombre de la tarea</label>
                <input
                  className="input"
                  placeholder="Ej: Documentos, Proyectos, Trabajo..."
                  value={name}
                  onChange={(e) => setName(e.target.value)}
                />
              </div>

              <div className="field">
                <label>Qué respaldar (carpetas locales o rutas de red \\servidor\carpeta)</label>
                <div className="row">
                  <input
                    className="input"
                    placeholder="Ej: C:\Proyectos o \\servidor\carpeta"
                    value={newSource}
                    onChange={(e) => setNewSource(e.target.value)}
                    onKeyDown={(e) => e.key === "Enter" && addSourceManual()}
                  />
                  <button type="button" className="btn" onClick={addSourceManual}>
                    Agregar
                  </button>
                  <button type="button" className="btn btn-primary" onClick={addSourceFolder}>
                    <FolderPlus size={14} /> Elegir...
                  </button>
                </div>
                {sources.length > 0 && (
                  <div style={{ display: "flex", flexDirection: "column", gap: 6, marginTop: 6 }}>
                    {sources.map((s) => (
                      <div
                        key={s}
                        className="row"
                        style={{
                          justifyContent: "space-between",
                          padding: "6px 10px",
                          background: "#0b1120",
                          borderRadius: 6,
                          border: "1px solid var(--border)",
                          fontFamily: "var(--mono)",
                          fontSize: 12,
                        }}
                      >
                        <span>{s}</span>
                        <button
                          type="button"
                          className="btn btn-danger btn-sm"
                          onClick={() => setSources(sources.filter((x) => x !== s))}
                        >
                          <Trash2 size={12} />
                        </button>
                      </div>
                    ))}
                  </div>
                )}
              </div>

              <div className="field">
                <div className="row" style={{ justifyContent: "space-between" }}>
                  <label>Dónde guardar (uno o varios destinos simultáneos)</label>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={() => setAddRepoOpen(true)}
                  >
                    <Plus size={13} /> Nuevo destino
                  </button>
                </div>

                {repositories.length === 0 ? (
                  <div
                    style={{
                      padding: "12px 14px",
                      borderRadius: 8,
                      border: "1px dashed var(--border)",
                      background: "#0b1120",
                      display: "flex",
                      alignItems: "center",
                      justifyContent: "space-between",
                      gap: 10,
                    }}
                  >
                    <span style={{ fontSize: 12.5, color: "var(--muted)" }}>
                      Todavía no agregaste ningún destino de almacenamiento.
                    </span>
                    <button
                      type="button"
                      className="btn btn-primary btn-sm"
                      onClick={() => setAddRepoOpen(true)}
                    >
                      <Plus size={13} /> Agregar destino ahora
                    </button>
                  </div>
                ) : (
                  <div style={{ display: "flex", flexDirection: "column", gap: 6 }}>
                    {repositories.map((r) => (
                      <label
                        key={r.id}
                        className="row"
                        style={{
                          padding: "8px 10px",
                          borderRadius: 7,
                          border: "1px solid var(--border)",
                          background: repoIds.includes(r.id) ? "rgba(59,130,246,0.12)" : "#0b1120",
                          cursor: "pointer",
                        }}
                      >
                        <input
                          type="checkbox"
                          checked={repoIds.includes(r.id)}
                          onChange={() => toggleRepo(r.id)}
                        />
                        <strong>{r.name}</strong>
                        <span
                          style={{ color: "var(--muted)", fontFamily: "var(--mono)", fontSize: 12 }}
                        >
                          {r.path}
                        </span>
                      </label>
                    ))}
                  </div>
                )}
              </div>

              <div className="grid-2">
                <div className="field">
                  <label>Programación</label>
                  <select
                    className="select"
                    value={scheduleKind}
                    onChange={(e) => setScheduleKind(e.target.value as "manual" | "daily")}
                  >
                    <option value="daily">Todos los días</option>
                    <option value="manual">Manual</option>
                  </select>
                </div>
                {scheduleKind === "daily" && (
                  <div className="field">
                    <label>Hora (HH:MM)</label>
                    <div className="row">
                      <input
                        type="number"
                        min={0}
                        max={23}
                        className="input"
                        value={schedHour}
                        onChange={(e) => setSchedHour(Number(e.target.value))}
                      />
                      <span>:</span>
                      <input
                        type="number"
                        min={0}
                        max={59}
                        className="input"
                        value={schedMin}
                        onChange={(e) => setSchedMin(Number(e.target.value))}
                      />
                    </div>
                  </div>
                )}
              </div>

              <div className="grid-2">
                <div className="field">
                  <label>Retención diaria mínima (días)</label>
                  <input
                    type="number"
                    min={1}
                    className="input"
                    value={dailyDays}
                    onChange={(e) => setDailyDays(Number(e.target.value))}
                  />
                </div>
                <div className="field">
                  <label>Mensuales distintas por cambios</label>
                  <input
                    type="number"
                    min={0}
                    className="input"
                    value={monthlyKeep}
                    onChange={(e) => setMonthlyKeep(Number(e.target.value))}
                  />
                </div>
              </div>

              <div>
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={() => setShowAdvanced((v) => !v)}
                >
                  {showAdvanced ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
                  Opciones avanzadas (exclusiones)
                </button>
                {showAdvanced && (
                  <div className="field" style={{ marginTop: 10 }}>
                    <label>Exclusiones (una por línea, ej: *.tmp, **/Temp/**, node_modules)</label>
                    <textarea
                      className="textarea"
                      value={excludesText}
                      onChange={(e) => setExcludesText(e.target.value)}
                      placeholder={"*.tmp\n**/Temp/**"}
                    />
                  </div>
                )}
              </div>
            </div>
            <div className="modal-footer">
              <button className="btn" onClick={() => setModalOpen(false)}>
                Cancelar
              </button>
              <button className="btn btn-primary" onClick={handleSave} disabled={saving}>
                {saving && <Loader2 size={14} className="spin" />}
                Guardar tarea
              </button>
            </div>
          </div>
        </div>
      )}

      <AddRepositoryModal
        open={addRepoOpen}
        onClose={() => setAddRepoOpen(false)}
        onCreated={async (newRepo) => {
          await onRefresh();
          setRepoIds((prev) => (prev.includes(newRepo.id) ? prev : [...prev, newRepo.id]));
        }}
        onNotify={onNotify}
      />
    </div>
  );
}
