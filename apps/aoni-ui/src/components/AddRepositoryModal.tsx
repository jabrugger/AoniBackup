import { useState } from "react";
import { Cloud, Copy, FolderPlus, HardDrive, KeyRound, Loader2, Network } from "lucide-react";
import { api } from "../api";
import type { RepositoryConfig } from "../types";

type StorageKind = "local" | "network" | "cloud_mounted";

interface Props {
  open: boolean;
  onClose: () => void;
  onCreated: (repo: RepositoryConfig) => Promise<void> | void;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

const STORAGE_KINDS: {
  id: StorageKind;
  label: string;
  hint: string;
  placeholder: string;
  namePlaceholder: string;
}[] = [
  {
    id: "local",
    label: "Disco local / USB",
    hint: "Disco interno, disco externo USB o partición local.",
    placeholder: "Ej: D:\\Backups\\AoniBackup",
    namePlaceholder: "Ej: Disco externo, Disco D...",
  },
  {
    id: "network",
    label: "Red local (SMB / UNC)",
    hint: "Carpeta compartida en otro equipo o NAS de tu red.",
    placeholder: "Ej: \\\\servidor\\backups\\AoniBackup",
    namePlaceholder: "Ej: Servidor LAN, NAS...",
  },
  {
    id: "cloud_mounted",
    label: "Unidad o carpeta en la nube",
    hint: "Cualquier almacenamiento en la nube montado o sincronizado como carpeta/unidad local.",
    placeholder: "Ej: C:\\Users\\...\\Nube\\AoniBackup o unidad montada",
    namePlaceholder: "Ej: Nube principal, Respaldo remoto...",
  },
];

export function AddRepositoryModal({ open, onClose, onCreated, onNotify }: Props) {
  const [kind, setKind] = useState<StorageKind>("local");
  const [name, setName] = useState("");
  const [path, setPath] = useState("");
  const [zstdLevel, setZstdLevel] = useState(3);
  const [minFreeMib, setMinFreeMib] = useState(512);
  const [existingKey, setExistingKey] = useState("");
  const [saving, setSaving] = useState(false);
  const [recoveryKeyResult, setRecoveryKeyResult] = useState<{
    repo: RepositoryConfig;
    key: string;
  } | null>(null);

  if (!open && !recoveryKeyResult) return null;

  const activeKind = STORAGE_KINDS.find((k) => k.id === kind) ?? STORAGE_KINDS[0];

  const pickRepoFolder = async () => {
    const picked = await api.pickFolder("Elegir carpeta destino del almacenamiento");
    if (picked) {
      setPath(picked);
      if (!name.trim()) {
        const parts = picked.replace(/[\\/]+$/, "").split(/[\\/]/);
        const suggested = parts[parts.length - 1] || "Destino";
        setName(suggested);
      }
    }
  };

  const resetForm = () => {
    setKind("local");
    setName("");
    setPath("");
    setZstdLevel(3);
    setMinFreeMib(512);
    setExistingKey("");
  };

  const handleAdd = async () => {
    if (!name.trim()) return onNotify("Ingresá un nombre para el destino", "error");
    if (!path.trim()) return onNotify("Ingresá o elegí la ubicación del destino", "error");

    setSaving(true);
    try {
      const res = await api.addRepository({
        name: name.trim(),
        path: path.trim(),
        zstd_level: zstdLevel,
        min_free_mib: minFreeMib > 0 ? minFreeMib : null,
        recovery_key: existingKey.trim() || null,
      });
      resetForm();
      await onCreated(res.repository);
      setRecoveryKeyResult({ repo: res.repository, key: res.recovery_key });
    } catch (err) {
      onNotify(String(err), "error");
    } finally {
      setSaving(false);
    }
  };

  const copyKey = async (key: string) => {
    await navigator.clipboard.writeText(key);
    onNotify("Recovery Key copiada al portapapeles", "ok");
  };

  if (recoveryKeyResult) {
    return (
      <div className="modal-backdrop" style={{ zIndex: 65 }}>
        <div className="modal">
          <div className="modal-header">
            <h3 className="row">
              <KeyRound size={17} color="#fbbf24" /> Guardá tu Recovery Key
            </h3>
          </div>
          <div className="modal-body">
            <p style={{ margin: 0, color: "var(--muted)" }}>
              El destino <strong>{recoveryKeyResult.repo.name}</strong> quedó inicializado con
              cifrado AES-256 y su clave ya se guardó en el administrador de credenciales del
              sistema para uso automático. Copiá esta clave en un lugar seguro para poder recuperar
              tus backups desde otro equipo:
            </p>
            <div className="recovery-box">{recoveryKeyResult.key}</div>
          </div>
          <div className="modal-footer">
            <button className="btn" onClick={() => copyKey(recoveryKeyResult.key)}>
              <Copy size={14} /> Copiar clave
            </button>
            <button
              className="btn btn-primary"
              onClick={() => {
                setRecoveryKeyResult(null);
                onClose();
              }}
            >
              Continuar
            </button>
          </div>
        </div>
      </div>
    );
  }

  return (
    <div className="modal-backdrop" style={{ zIndex: 60 }}>
      <div className="modal">
        <div className="modal-header">
          <h3>Nuevo destino de almacenamiento</h3>
          <button
            className="btn btn-sm"
            onClick={() => {
              resetForm();
              onClose();
            }}
          >
            Cerrar
          </button>
        </div>
        <div className="modal-body">
          <div className="field">
            <label>Tipo de almacenamiento</label>
            <div style={{ display: "grid", gridTemplateColumns: "repeat(3, 1fr)", gap: 8 }}>
              {STORAGE_KINDS.map((item) => {
                const Icon =
                  item.id === "local" ? HardDrive : item.id === "network" ? Network : Cloud;
                const active = kind === item.id;
                return (
                  <button
                    key={item.id}
                    type="button"
                    className="btn"
                    style={{
                      flexDirection: "column",
                      alignItems: "flex-start",
                      padding: "10px 10px",
                      background: active ? "rgba(59, 130, 246, 0.16)" : "#0b1120",
                      borderColor: active ? "rgba(59, 130, 246, 0.6)" : "var(--border)",
                      color: active ? "#93c5fd" : "var(--text)",
                    }}
                    onClick={() => setKind(item.id)}
                  >
                    <Icon size={16} />
                    <span style={{ fontSize: 12.5, textAlign: "left" }}>{item.label}</span>
                  </button>
                );
              })}
            </div>
            <span style={{ fontSize: 12, color: "var(--muted)" }}>{activeKind.hint}</span>
          </div>

          <div className="field">
            <label>Ubicación</label>
            <div className="row">
              <input
                className="input"
                placeholder={activeKind.placeholder}
                value={path}
                onChange={(e) => setPath(e.target.value)}
              />
              <button type="button" className="btn btn-primary" onClick={pickRepoFolder}>
                <FolderPlus size={14} /> Elegir...
              </button>
            </div>
          </div>

          <div className="field">
            <label>Nombre para identificar este destino</label>
            <input
              className="input"
              placeholder={activeKind.namePlaceholder}
              value={name}
              onChange={(e) => setName(e.target.value)}
            />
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
            <label>Recovery Key existente (opcional — solo si conectás un backup ya creado)</label>
            <input
              className="input"
              placeholder="Dejar vacío para generar una clave nueva automáticamente"
              value={existingKey}
              onChange={(e) => setExistingKey(e.target.value)}
            />
          </div>
        </div>
        <div className="modal-footer">
          <button
            className="btn"
            onClick={() => {
              resetForm();
              onClose();
            }}
          >
            Cancelar
          </button>
          <button className="btn btn-primary" onClick={handleAdd} disabled={saving}>
            {saving && <Loader2 size={14} className="spin" />}
            Inicializar y guardar
          </button>
        </div>
      </div>
    </div>
  );
}
