import { useState } from "react";
import {
  CheckCircle2,
  Copy,
  FolderPlus,
  HardDrive,
  KeyRound,
  Loader2,
  Plus,
  ShieldCheck,
  Trash2,
} from "lucide-react";
import { api } from "../api";
import { formatBytes, formatDateTime, formatDuration, type RepositoryConfig } from "../types";

interface Props {
  repositories: RepositoryConfig[];
  onRefresh: () => Promise<void>;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

export function RepositoriesView({ repositories, onRefresh, onNotify }: Props) {
  const [modalOpen, setModalOpen] = useState(false);
  const [name, setName] = useState("");
  const [path, setPath] = useState("");
  const [zstdLevel, setZstdLevel] = useState(3);
  const [minFreeMib, setMinFreeMib] = useState(512);
  const [existingKey, setExistingKey] = useState("");
  const [saving, setSaving] = useState(false);

  const [recoveryKeyModal, setRecoveryKeyModal] = useState<{
    repoName: string;
    key: string;
  } | null>(null);
  const [checkingId, setCheckingId] = useState<string | null>(null);

  const pickRepoFolder = async () => {
    const picked = await api.pickFolder("Elegir carpeta destino del repositorio");
    if (picked) setPath(picked);
  };

  const handleAdd = async () => {
    if (!name.trim()) return onNotify("Ingresá un nombre para el destino", "error");
    if (!path.trim()) return onNotify("Ingresá o elegí la ruta del destino", "error");

    setSaving(true);
    try {
      const res = await api.addRepository({
        name: name.trim(),
        path: path.trim(),
        zstd_level: zstdLevel,
        min_free_mib: minFreeMib > 0 ? minFreeMib : null,
        recovery_key: existingKey.trim() || null,
      });
      setModalOpen(false);
      setName("");
      setPath("");
      setExistingKey("");
      await onRefresh();
      setRecoveryKeyModal({ repoName: res.repository.name, key: res.recovery_key });
    } catch (err) {
      onNotify(String(err), "error");
    } finally {
      setSaving(false);
    }
  };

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
      onNotify(`Repositorio "${repo.name}" quitado`, "ok");
    } catch (err) {
      onNotify(String(err), "error");
    }
  };

  const copyKey = async (key: string) => {
    await navigator.clipboard.writeText(key);
    onNotify("Recovery Key copiada al portapapeles", "ok");
  };

  return (
    <div>
      <div className="row" style={{ justifyContent: "space-between", marginBottom: 16 }}>
        <span style={{ color: "var(--muted)", fontSize: 13 }}>
          Un repositorio unificado por destino deduplica incluso entre tareas distintas.
        </span>
        <button className="btn btn-primary" onClick={() => setModalOpen(true)}>
          <Plus size={15} /> Agregar destino
        </button>
      </div>

      {repositories.length === 0 ? (
        <div className="empty-state">
          <HardDrive size={36} />
          <h3>Todavía no hay destinos configurados</h3>
          <p>
            Agregá una carpeta local (ej. <code>E:\AoniBackup</code>), un recurso SMB (
            <code>\\servidor\backups</code>) o una unidad montada (<code>P:\...</code>).
          </p>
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

      {modalOpen && (
        <div className="modal-backdrop">
          <div className="modal">
            <div className="modal-header">
              <h3>Agregar repositorio destino</h3>
              <button className="btn btn-sm" onClick={() => setModalOpen(false)}>
                Cerrar
              </button>
            </div>
            <div className="modal-body">
              <div className="field">
                <label>Nombre amigable</label>
                <input
                  className="input"
                  placeholder="Ej: Disco E, NAS Oficina, pCloud..."
                  value={name}
                  onChange={(e) => setName(e.target.value)}
                />
              </div>

              <div className="field">
                <label>Ruta del destino (local, unidad virtual o red UNC)</label>
                <div className="row">
                  <input
                    className="input"
                    placeholder="Ej: E:\AoniBackup o \\nas\backups\AoniBackup"
                    value={path}
                    onChange={(e) => setPath(e.target.value)}
                  />
                  <button className="btn btn-primary" onClick={pickRepoFolder}>
                    <FolderPlus size={14} /> Elegir...
                  </button>
                </div>
              </div>

              <div className="grid-2">
                <div className="field">
                  <label>Compresión Zstandard (1 rápido – 19 máx)</label>
                  <input
                    type="number"
                    min={1}
                    max={22}
                    className="input"
                    value={zstdLevel}
                    onChange={(e) => setZstdLevel(Number(e.target.value))}
                  />
                </div>
                <div className="field">
                  <label>Espacio libre mínimo (MiB)</label>
                  <input
                    type="number"
                    min={0}
                    className="input"
                    value={minFreeMib}
                    onChange={(e) => setMinFreeMib(Number(e.target.value))}
                  />
                </div>
              </div>

              <div className="field">
                <label>Recovery Key existente (opcional — solo si conectás un repo ya creado)</label>
                <input
                  className="input"
                  placeholder="Dejar vacío para generar una clave nueva automáticamente"
                  value={existingKey}
                  onChange={(e) => setExistingKey(e.target.value)}
                />
              </div>
            </div>
            <div className="modal-footer">
              <button className="btn" onClick={() => setModalOpen(false)}>
                Cancelar
              </button>
              <button className="btn btn-primary" onClick={handleAdd} disabled={saving}>
                {saving && <Loader2 size={14} className="spin" />}
                Inicializar y guardar
              </button>
            </div>
          </div>
        </div>
      )}

      {recoveryKeyModal && (
        <div className="modal-backdrop">
          <div className="modal">
            <div className="modal-header">
              <h3 className="row">
                <KeyRound size={17} color="#fbbf24" /> Guardá tu Recovery Key
              </h3>
            </div>
            <div className="modal-body">
              <p style={{ margin: 0, color: "var(--muted)" }}>
                El repositorio <strong>{recoveryKeyModal.repoName}</strong> quedó cifrado y su clave
                ya está guardada en <strong>Windows Credential Manager</strong> para el uso diario.
                Copiá esta clave en un lugar seguro para poder recuperar tus backups si cambiás de PC:
              </p>
              <div className="recovery-box">{recoveryKeyModal.key}</div>
            </div>
            <div className="modal-footer">
              <button className="btn" onClick={() => copyKey(recoveryKeyModal.key)}>
                <Copy size={14} /> Copiar clave
              </button>
              <button className="btn btn-primary" onClick={() => setRecoveryKeyModal(null)}>
                Ya la guardé
              </button>
            </div>
          </div>
        </div>
      )}
    </div>
  );
}
