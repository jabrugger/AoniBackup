import { useState } from "react";
import { Download, FileText, RefreshCw } from "lucide-react";
import { api } from "../api";
import {
  formatBytes,
  formatDateTime,
  formatDuration,
  type LogEntry,
  type TaskRunRecord,
} from "../types";

interface Props {
  runs: TaskRunRecord[];
  onRefresh: () => Promise<void>;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

export function RunsView({ runs, onRefresh, onNotify }: Props) {
  const [expandedRunId, setExpandedRunId] = useState<string | null>(null);
  const [logs, setLogs] = useState<LogEntry[]>([]);
  const [loadingLogs, setLoadingLogs] = useState(false);

  const toggleLogs = async (runId: string) => {
    if (expandedRunId === runId) {
      setExpandedRunId(null);
      return;
    }
    setExpandedRunId(runId);
    setLoadingLogs(true);
    try {
      setLogs(await api.listRunLogs(runId));
    } catch (err) {
      onNotify(String(err), "error");
    } finally {
      setLoadingLogs(false);
    }
  };

  const handleExportConfig = async () => {
    const dest = await api.pickSaveJson("aonibackup-config.json");
    if (!dest) return;
    try {
      const sha = await api.exportConfigFile(dest);
      onNotify(`Configuración exportada (SHA-256: ${sha.slice(0, 12)}...) sin secretos`, "ok");
    } catch (err) {
      onNotify(`Error al exportar configuración: ${err}`, "error");
    }
  };

  return (
    <div>
      <div className="row" style={{ justifyContent: "space-between", marginBottom: 16 }}>
        <span style={{ color: "var(--muted)", fontSize: 13 }}>
          Últimas {runs.length} ejecuciones registradas en SQLite
        </span>
        <div className="row">
          <button className="btn btn-sm" onClick={handleExportConfig}>
            <Download size={13} /> Exportar configuración (sin claves)
          </button>
          <button className="btn btn-sm" onClick={onRefresh}>
            <RefreshCw size={13} /> Actualizar
          </button>
        </div>
      </div>

      {runs.length === 0 ? (
        <div className="empty-state">
          <FileText size={36} />
          <h3>Sin historial todavía</h3>
          <p>Cuando ejecutes una tarea, acá vas a ver el detalle por destino y los logs completos.</p>
        </div>
      ) : (
        <div className="card-grid">
          {runs.map((run) => {
            const pillClass =
              run.status === "success"
                ? "pill-ok"
                : run.status === "partial"
                ? "pill-warn"
                : run.status === "failed"
                ? "pill-err"
                : "pill-info";

            return (
              <div key={run.id} className="card">
                <div className="card-row">
                  <div>
                    <h3 className="card-title">
                      {run.task_name}
                      <span className={`pill ${pillClass}`}>{run.status}</span>
                    </h3>
                    <div className="meta-row">
                      <span>Inicio: {formatDateTime(run.started_at)}</span>
                      {run.summary && <span>{run.summary}</span>}
                    </div>
                  </div>
                  <button className="btn btn-sm" onClick={() => toggleLogs(run.id)}>
                    <FileText size={13} /> {expandedRunId === run.id ? "Ocultar logs" : "Ver logs"}
                  </button>
                </div>

                {run.destination_results.length > 0 && (
                  <div style={{ marginTop: 10, display: "grid", gap: 6 }}>
                    {run.destination_results.map((d) => (
                      <div
                        key={d.repository_id}
                        style={{
                          padding: "7px 10px",
                          borderRadius: 7,
                          background: "#0b1120",
                          border: "1px solid var(--border)",
                          fontSize: 12,
                          display: "flex",
                          justifyContent: "space-between",
                          gap: 10,
                          flexWrap: "wrap",
                        }}
                      >
                        <span>
                          <strong>{d.repository_name}</strong>{" "}
                          <span style={{ color: "var(--muted)" }}>({d.status})</span>
                        </span>
                        {d.error_message ? (
                          <span style={{ color: "#fca5a5" }}>{d.error_message}</span>
                        ) : (
                          <span style={{ color: "var(--muted)" }}>
                            Nuevos/Modif/Sin cambios: {d.files_new}/{d.files_changed}/
                            {d.files_unmodified} · Escrito:{" "}
                            <strong>{formatBytes(d.data_added_packed_bytes)}</strong> ·{" "}
                            {formatDuration(d.duration_ms)}
                            {d.pruned_snapshots > 0 && ` · Purgados: ${d.pruned_snapshots}`}
                          </span>
                        )}
                      </div>
                    ))}
                  </div>
                )}

                {expandedRunId === run.id && (
                  <div className="log-box" style={{ marginTop: 10 }}>
                    {loadingLogs ? (
                      <div>Cargando logs...</div>
                    ) : (
                      logs.map((l) => (
                        <div key={l.id}>
                          <span style={{ color: "#64748b" }}>[{formatDateTime(l.timestamp)}]</span>{" "}
                          <span
                            style={{
                              color:
                                l.level === "ERROR"
                                  ? "#f87171"
                                  : l.level === "WARN"
                                  ? "#fbbf24"
                                  : "#60a5fa",
                            }}
                          >
                            {l.level.padEnd(5)}
                          </span>{" "}
                          {l.message}
                        </div>
                      ))
                    )}
                  </div>
                )}
              </div>
            );
          })}
        </div>
      )}
    </div>
  );
}
