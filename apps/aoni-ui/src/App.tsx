import { useCallback, useEffect, useState } from "react";
import { FolderSearch, HardDrive, History, ListChecks, Shield } from "lucide-react";
import { api } from "./api";
import { ExplorerView } from "./components/ExplorerView";
import { RepositoriesView } from "./components/RepositoriesView";
import { RunsView } from "./components/RunsView";
import { TasksView } from "./components/TasksView";
import type { RepositoryConfig, TaskConfig, TaskRunRecord } from "./types";

type Tab = "tasks" | "explorer" | "repositories" | "runs";

export function App() {
  const [tab, setTab] = useState<Tab>("tasks");
  const [repositories, setRepositories] = useState<RepositoryConfig[]>([]);
  const [tasks, setTasks] = useState<TaskConfig[]>([]);
  const [runs, setRuns] = useState<TaskRunRecord[]>([]);
  const [runningTaskIds, setRunningTaskIds] = useState<Set<string>>(new Set());
  const [toast, setToast] = useState<{ msg: string; kind: "ok" | "error" } | null>(null);

  const notify = useCallback((msg: string, kind: "ok" | "error" = "ok") => {
    setToast({ msg, kind });
    window.setTimeout(() => {
      setToast((curr) => (curr?.msg === msg ? null : curr));
    }, 5000);
  }, []);

  const refreshAll = useCallback(async () => {
    try {
      const [r, t, h] = await Promise.all([
        api.listRepositories(),
        api.listTasks(),
        api.listRuns(null, 50),
      ]);
      setRepositories(r);
      setTasks(t);
      setRuns(h);
    } catch (err) {
      notify(`Error al cargar datos: ${err}`, "error");
    }
  }, [notify]);

  useEffect(() => {
    void refreshAll();
  }, [refreshAll]);

  const handleRunTask = async (task: TaskConfig) => {
    setRunningTaskIds((prev) => new Set(prev).add(task.id));
    notify(`Iniciando backup "${task.name}"...`, "ok");
    try {
      const run = await api.runTaskNow(task.id);
      await refreshAll();
      notify(
        `Tarea "${task.name}" finalizada: ${run.status} (${run.summary ?? ""})`,
        run.status === "failed" ? "error" : "ok",
      );
    } catch (err) {
      notify(`Error ejecutando "${task.name}": ${err}`, "error");
    } finally {
      setRunningTaskIds((prev) => {
        const next = new Set(prev);
        next.delete(task.id);
        return next;
      });
    }
  };

  const titles: Record<Tab, { title: string; subtitle: string }> = {
    tasks: {
      title: "Tareas de Backup",
      subtitle: "Rápido, deduplicado con zstd y cifrado transparente en múltiples destinos",
    },
    explorer: {
      title: "Explorador de Backups",
      subtitle: "Navegá versiones, previsualizá en memoria y abrí archivos sin extraer el backup",
    },
    repositories: {
      title: "Destinos de Almacenamiento",
      subtitle: "Discos locales/USB, carpetas compartidas en red (SMB) y almacenamiento en la nube",
    },
    runs: {
      title: "Historial y Logs",
      subtitle: "Auditoría de ejecuciones, ahorro por deduplicación y exportación de configuración",
    },
  };

  return (
    <div className="app-shell">
      <aside className="sidebar">
        <div className="brand">
          <div className="brand-mark">
            <Shield size={18} />
          </div>
          <div>
            <h1>AoniBackup</h1>
            <span>v0.1 · Motor Rust + zstd</span>
          </div>
        </div>

        <button
          className={`nav-btn ${tab === "tasks" ? "active" : ""}`}
          onClick={() => setTab("tasks")}
        >
          <ListChecks size={16} /> Tareas
        </button>
        <button
          className={`nav-btn ${tab === "explorer" ? "active" : ""}`}
          onClick={() => setTab("explorer")}
        >
          <FolderSearch size={16} /> Explorador
        </button>
        <button
          className={`nav-btn ${tab === "repositories" ? "active" : ""}`}
          onClick={() => setTab("repositories")}
        >
          <HardDrive size={16} /> Destinos
        </button>
        <button
          className={`nav-btn ${tab === "runs" ? "active" : ""}`}
          onClick={() => setTab("runs")}
        >
          <History size={16} /> Historial y Logs
        </button>

        <div className="sidebar-footer">
          Licencia MIT · Formato Restic v2
          <br />
          {repositories.length} destino(s) · {tasks.length} tarea(s)
        </div>
      </aside>

      <main className="main-area">
        <header className="topbar">
          <div>
            <h2>{titles[tab].title}</h2>
            <p>{titles[tab].subtitle}</p>
          </div>
        </header>

        <section className="content">
          {tab === "tasks" && (
            <TasksView
              tasks={tasks}
              repositories={repositories}
              runs={runs}
              runningTaskIds={runningTaskIds}
              onRefresh={refreshAll}
              onRunTask={handleRunTask}
              onNotify={notify}
            />
          )}
          {tab === "explorer" && (
            <ExplorerView
              repositories={repositories}
              onRefresh={refreshAll}
              onNotify={notify}
            />
          )}
          {tab === "repositories" && (
            <RepositoriesView
              repositories={repositories}
              onRefresh={refreshAll}
              onNotify={notify}
            />
          )}
          {tab === "runs" && (
            <RunsView runs={runs} onRefresh={refreshAll} onNotify={notify} />
          )}
        </section>
      </main>

      {toast && <div className={`toast ${toast.kind}`}>{toast.msg}</div>}
    </div>
  );
}
