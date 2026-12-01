import { useEffect, useMemo, useState } from "react";
import {
  Download,
  ExternalLink,
  Eye,
  File,
  Folder,
  Loader2,
  Plus,
  RefreshCw,
  Search,
} from "lucide-react";
import { api } from "../api";
import {
  formatBytes,
  formatDateTime,
  formatDuration,
  type FileEntry,
  type FilePreviewResponse,
  type RepositoryConfig,
  type SnapshotSummary,
} from "../types";
import { AddRepositoryModal } from "./AddRepositoryModal";

interface Props {
  repositories: RepositoryConfig[];
  onRefresh: () => Promise<void>;
  onNotify: (msg: string, kind?: "ok" | "error") => void;
}

export function ExplorerView({ repositories, onRefresh, onNotify }: Props) {
  const [addRepoOpen, setAddRepoOpen] = useState(false);
  const [selectedRepoId, setSelectedRepoId] = useState<string>(repositories[0]?.id ?? "");
  const [snapshots, setSnapshots] = useState<SnapshotSummary[]>([]);
  const [loadingSnaps, setLoadingSnaps] = useState(false);

  const [selectedSnap, setSelectedSnap] = useState<SnapshotSummary | null>(null);
  const [files, setFiles] = useState<FileEntry[]>([]);
  const [loadingFiles, setLoadingFiles] = useState(false);
  const [search, setSearch] = useState("");

  const [selectedFile, setSelectedFile] = useState<FileEntry | null>(null);
  const [preview, setPreview] = useState<FilePreviewResponse | null>(null);
  const [loadingPreview, setLoadingPreview] = useState(false);
  const [openingFile, setOpeningFile] = useState(false);
  const [restoring, setRestoring] = useState(false);

  useEffect(() => {
    if (!selectedRepoId && repositories.length > 0) {
      setSelectedRepoId(repositories[0].id);
    }
  }, [repositories, selectedRepoId]);

  const loadSnapshots = async (repoId: string) => {
    if (!repoId) return;
    setLoadingSnaps(true);
    setSelectedSnap(null);
    setFiles([]);
    setSelectedFile(null);
    setPreview(null);
    try {
      const list = await api.listSnapshots(repoId);
      setSnapshots(list);
      if (list.length > 0) {
        await selectSnapshot(repoId, list[0]);
      }
    } catch (err) {
      onNotify(`No se pudieron cargar snapshots: ${err}`, "error");
    } finally {
      setLoadingSnaps(false);
    }
  };

  useEffect(() => {
    if (selectedRepoId) {
      void loadSnapshots(selectedRepoId);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedRepoId]);

  const selectSnapshot = async (repoId: string, snap: SnapshotSummary) => {
    setSelectedSnap(snap);
    setSelectedFile(null);
    setPreview(null);
    setLoadingFiles(true);
    try {
      const entries = await api.listSnapshotFiles(repoId, snap.id, null, true);
      setFiles(entries);
    } catch (err) {
      onNotify(`Error al listar archivos: ${err}`, "error");
    } finally {
      setLoadingFiles(false);
    }
  };

  const filteredFiles = useMemo(() => {
    const q = search.trim().toLowerCase();
    const list = q ? files.filter((f) => f.path.toLowerCase().includes(q)) : files;
    return list.slice(0, 1500);
  }, [files, search]);

  const handleSelectFile = async (entry: FileEntry) => {
    setSelectedFile(entry);
    setPreview(null);
    if (entry.is_dir || !selectedSnap) return;

    setLoadingPreview(true);
    try {
      const res = await api.previewSnapshotFile(selectedRepoId, selectedSnap.id, entry.path);
      setPreview(res);
    } catch (err) {
      onNotify(`Error al previsualizar: ${err}`, "error");
    } finally {
      setLoadingPreview(false);
    }
  };

  const handleOpenFile = async (entry: FileEntry) => {
    if (entry.is_dir || !selectedSnap) return;
    setOpeningFile(true);
    try {
      const res = await api.openSnapshotFile(selectedRepoId, selectedSnap.id, entry.path);
      onNotify(
        `Archivo abierto en solo lectura (${formatBytes(res.size)} en ${formatDuration(res.duration_ms)}) sin extraer el backup`,
        "ok",
      );
    } catch (err) {
      onNotify(`No se pudo abrir el archivo: ${err}`, "error");
    } finally {
      setOpeningFile(false);
    }
  };

  const handleRestore = async (subpath: string | null) => {
    if (!selectedSnap) return;
    const dest = await api.pickFolder(
      subpath
        ? `Elegir carpeta destino para restaurar "${subpath}"`
        : "Elegir carpeta nueva para restaurar el snapshot completo",
    );
    if (!dest) return;

    setRestoring(true);
    try {
      const rep = await api.restoreSnapshot(selectedRepoId, selectedSnap.id, subpath, dest);
      onNotify(
        `Restauración completada en ${formatDuration(rep.duration_ms)} -> ${rep.destination}`,
        "ok",
      );
    } catch (err) {
      onNotify(`Error al restaurar: ${err}`, "error");
    } finally {
      setRestoring(false);
    }
  };

  if (repositories.length === 0) {
    return (
      <>
        <div className="empty-state">
          <Folder size={36} />
          <h3>Todavía no hay destinos para explorar</h3>
          <p>
            Agregá un destino de almacenamiento nuevo o conectá uno existente con su Recovery Key
            para explorar y restaurar snapshots.
          </p>
          <button
            className="btn btn-primary"
            style={{ marginTop: 12 }}
            onClick={() => setAddRepoOpen(true)}
          >
            <Plus size={15} /> Agregar o conectar destino
          </button>
        </div>
        <AddRepositoryModal
          open={addRepoOpen}
          onClose={() => setAddRepoOpen(false)}
          onCreated={async (repo) => {
            await onRefresh();
            setSelectedRepoId(repo.id);
          }}
          onNotify={onNotify}
        />
      </>
    );
  }

  return (
    <div style={{ display: "flex", flexDirection: "column", gap: 12, height: "100%" }}>
      <div className="row" style={{ justifyContent: "space-between" }}>
        <div className="row" style={{ flex: 1, maxWidth: 480 }}>
          <select
            className="select"
            value={selectedRepoId}
            onChange={(e) => setSelectedRepoId(e.target.value)}
          >
            {repositories.map((r) => (
              <option key={r.id} value={r.id}>
                {r.name} ({r.path})
              </option>
            ))}
          </select>
          <button
            className="btn btn-sm"
            onClick={() => loadSnapshots(selectedRepoId)}
            disabled={loadingSnaps}
          >
            <RefreshCw size={13} className={loadingSnaps ? "spin" : ""} /> Actualizar
          </button>
        </div>

        {selectedSnap && (
          <div className="row">
            {selectedFile && !selectedFile.is_dir && (
              <button
                className="btn btn-sm"
                onClick={() => handleOpenFile(selectedFile)}
                disabled={openingFile}
              >
                {openingFile ? <Loader2 size={13} className="spin" /> : <ExternalLink size={13} />}
                Abrir archivo
              </button>
            )}
            {selectedFile && (
              <button
                className="btn btn-sm"
                onClick={() => handleRestore(selectedFile.path)}
                disabled={restoring}
              >
                <Download size={13} /> Restaurar selección
              </button>
            )}
            <button
              className="btn btn-primary btn-sm"
              onClick={() => handleRestore(null)}
              disabled={restoring}
            >
              {restoring ? <Loader2 size={13} className="spin" /> : <Download size={13} />}
              Restaurar snapshot
            </button>
          </div>
        )}
      </div>

      <div className="explorer-layout">
        {/* Column 1: Snapshots Timeline */}
        <div className="pane">
          <div className="pane-header">
            <span>Versiones ({snapshots.length})</span>
            {loadingSnaps && <Loader2 size={13} className="spin" />}
          </div>
          <div className="pane-body">
            {snapshots.length === 0 && !loadingSnaps ? (
              <div style={{ padding: 14, color: "var(--muted)", fontSize: 12.5 }}>
                Este repositorio todavía no tiene snapshots.
              </div>
            ) : (
              snapshots.map((s) => {
                const isPartial = s.tags.includes("partial");
                return (
                  <button
                    key={s.id}
                    className={`list-item ${selectedSnap?.id === s.id ? "selected" : ""}`}
                    onClick={() => selectSnapshot(selectedRepoId, s)}
                  >
                    <div className="row" style={{ justifyContent: "space-between", width: "100%" }}>
                      <strong style={{ fontSize: 12.5 }}>{formatDateTime(s.time)}</strong>
                      {isPartial && <span className="pill pill-warn">Parcial</span>}
                    </div>
                    <span style={{ fontSize: 11.5, color: "var(--muted)", fontFamily: "var(--mono)" }}>
                      {s.short_id} · {s.total_files ?? "?"} archivos · {formatBytes(s.total_bytes)}
                    </span>
                  </button>
                );
              })
            )}
          </div>
        </div>

        {/* Column 2: Files List + Search */}
        <div className="pane">
          <div className="pane-header">
            <div className="row" style={{ flex: 1 }}>
              <Search size={14} color="#94a3b8" />
              <input
                className="input"
                style={{ padding: "4px 8px", fontSize: 12.5 }}
                placeholder="Buscar archivo o carpeta (doble clic para abrir sin extraer)..."
                value={search}
                onChange={(e) => setSearch(e.target.value)}
              />
            </div>
            <span style={{ color: "var(--muted)", fontSize: 11.5, whiteSpace: "nowrap" }}>
              {loadingFiles ? (
                <Loader2 size={13} className="spin" />
              ) : (
                `${filteredFiles.length}${files.length > 1500 ? ` / ${files.length}` : ""}`
              )}
            </span>
          </div>
          <div className="pane-body">
            {filteredFiles.map((f) => (
              <div
                key={f.path}
                className={`file-row ${selectedFile?.path === f.path ? "selected" : ""}`}
                onClick={() => handleSelectFile(f)}
                onDoubleClick={() => !f.is_dir && handleOpenFile(f)}
              >
                {f.is_dir ? (
                  <Folder size={15} color="#60a5fa" />
                ) : (
                  <File size={14} color="#94a3b8" />
                )}
                <span className="file-path" title={f.path}>
                  {f.path}
                </span>
                <span className="file-size">{f.is_dir ? "" : formatBytes(f.size)}</span>
              </div>
            ))}
          </div>
        </div>

        {/* Column 3: Zero-extract In-Memory Preview */}
        <div className="pane">
          <div className="pane-header">
            <span className="row">
              <Eye size={14} /> Vista previa en memoria
            </span>
            {preview && (
              <span className="pill pill-info">{formatDuration(preview.duration_ms)}</span>
            )}
          </div>
          <div className="pane-body" style={{ display: "flex", flexDirection: "column", gap: 10 }}>
            {!selectedFile ? (
              <div style={{ padding: 16, color: "var(--muted)", fontSize: 12.5 }}>
                Hacé clic en un archivo para previsualizarlo directo desde el repositorio (sin escribir
                nada en disco), o <strong>doble clic</strong> para abrirlo con su programa asociado.
              </div>
            ) : selectedFile.is_dir ? (
              <div style={{ padding: 16, color: "var(--muted)", fontSize: 12.5 }}>
                Carpeta seleccionada: <code>{selectedFile.path}</code>. Podés restaurar esta carpeta
                usando <strong>Restaurar selección</strong>.
              </div>
            ) : loadingPreview ? (
              <div className="row" style={{ padding: 16, color: "var(--muted)" }}>
                <Loader2 size={15} className="spin" /> Leyendo bloques en memoria...
              </div>
            ) : preview ? (
              <>
                <div style={{ fontSize: 11.5, color: "var(--muted)" }}>
                  <div style={{ fontFamily: "var(--mono)", color: "var(--text)", wordBreak: "break-all" }}>
                    {selectedFile.path}
                  </div>
                  <div style={{ marginTop: 4 }}>
                    Tamaño: {formatBytes(preview.total_size)} · 0 escrituras en disco
                    {preview.truncated && " · Vista truncada a 128 KiB"}
                  </div>
                </div>

                {preview.kind === "image" ? (
                  <img className="preview-img" src={preview.content} alt={selectedFile.path} />
                ) : preview.kind === "text" ? (
                  <pre className="preview-code">{preview.content}</pre>
                ) : (
                  <div style={{ padding: 16, textAlign: "center", color: "var(--muted)" }}>
                    <p>Archivo binario ({formatBytes(preview.total_size)}).</p>
                    <button
                      className="btn btn-primary btn-sm"
                      onClick={() => handleOpenFile(selectedFile)}
                      disabled={openingFile}
                    >
                      <ExternalLink size={13} /> Abrir con aplicación asociada
                    </button>
                  </div>
                )}
              </>
            ) : null}
          </div>
        </div>
      </div>
    </div>
  );
}
