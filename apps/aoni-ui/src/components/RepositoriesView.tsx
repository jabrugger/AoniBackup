import { useState } from "react";
import { CheckCircle2, HardDrive, Loader2, Plus, ShieldCheck, Trash2 } from "lucide-react";
import { api } from "../api";
import { formatBytes, formatDateTime, formatDuration, type RepositoryConfig } from "../types";
import { AddRepositoryModal } from "./AddRepositoryModal";

interface Props {
  repositories: RepositoryConfig[];
  onRefresh: () => Promise<void>;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

export function RepositoriesView({ repositories, onRefresh, onNotify }: Props) {
  const [modalOpen, setModalOpen] = useState(false);
  const [checkingId, setCheckingId] = useState<string | null>(null);

  const handleCheck = async (repo: RepositoryConfig) => {
    setCheckingId(repo.id);
    try {
      const rep = await api.checkRepository(repo.id, false);
      onNotify(
        rep.ok
          ? `Integridad OK en "${repo.name}" (${formatDuration(rep.duration_ms)})`
          : `Advertencia de integridad en "${repo.name}"`,
        rep.ok ? "ok" : "error",
      );
    } catch (err) {
      onNotify(`Error al verificar "${repo.name}": ${err}`, "error");
    } finally {
      setCheckingId(null);
    }
  };

  const handleDelete = async (repo: RepositoryConfig) => {
    if (
      !window.confirm(
        `¿Quitar "${repo.name}" de AoniBackup? Los archivos de backup en "${repo.path}" no se borran del disco.`,
      )
    ) {
      return;
    }
    try {
      await api.deleteRepository(repo.id);
      await onRefresh();
      onNotify(`Destino "${repo.name}" quitado`, "ok");
    } catch (err) {
      onNotify(String(err), "error");
    }
  };

  return (
    <div>
      <div className="row" style={{ justifyContent: "space-between", marginBottom: 16 }}>
        <span style={{ color: "var(--muted)", fontSize: 13 }}>
          Cada destino mantiene un repositorio deduplicado compartido entre tus tareas.
        </span>
        <button className="btn btn-primary" onClick={() => setModalOpen(true)}>
          <Plus size={15} /> Nuevo destino
        </button>
      </div>

      {repositories.length === 0 ? (
        <div className="empty-state">
          <HardDrive size={36} />
          <h3>Todavía no hay destinos de almacenamiento</h3>
          <p>
            Agregá un disco local/USB, una carpeta compartida en red (SMB) o una unidad
            sincronizada en la nube.
          </p>
          <button
            className="btn btn-primary"
            style={{ marginTop: 12 }}
            onClick={() => setModalOpen(true)}
          >
            <Plus size={15} /> Agregar primer destino
          </button>
        </div>
      ) : (
        <div className="card-grid">
          {repositories.map((repo) => (
            <div key={repo.id} className="card">
              <div className="card-row">
                <div>
                  <h3 className="card-title">
                    <HardDrive size={16} color="#60a5fa" />
                    {repo.name}
                    <span className="pill pill-ok">
                      <ShieldCheck size={12} /> AES-256 + zstd:{repo.zstd_level}
                    </span>
                  </h3>
                  <div className="meta-row">
                    <span style={{ fontFamily: "var(--mono)", color: "var(--text)" }}>
                      {repo.path}
                    </span>
                  </div>
                  <div className="meta-row">
                    <span>Espacio libre mínimo: {formatBytes(repo.min_free_bytes)}</span>
                    <span>Creado: {formatDateTime(repo.created_at)}</span>
                  </div>
                </div>
                <div className="row">
                  <button
                    className="btn btn-sm"
                    disabled={checkingId === repo.id}
                    onClick={() => handleCheck(repo)}
                  >
                    {checkingId === repo.id ? (
                      <Loader2 size={13} className="spin" />
                    ) : (
                      <CheckCircle2 size={13} />
                    )}
                    Verificar
                  </button>
                  <button className="btn btn-danger btn-sm" onClick={() => handleDelete(repo)}>
                    <Trash2 size={13} />
                  </button>
                </div>
              </div>
            </div>
          ))}
        </div>
      )}

      <AddRepositoryModal
        open={modalOpen}
        onClose={() => setModalOpen(false)}
        onCreated={async () => {
          await onRefresh();
        }}
        onNotify={onNotify}
      />
    </div>
  );
}
