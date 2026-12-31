; AoniBackup - Windows x64 Installer Script (Inno Setup 7)
; Build: "C:\Program Files\Inno Setup 7\ISCC.exe" installer\AoniBackup.iss
; Override version: ISCC.exe /DMyAppVersion=0.2.0 installer\AoniBackup.iss

#ifndef MyAppVersion
  #define MyAppVersion "0.2.0-beta"
#endif

#define MyAppName "AoniBackup"
#define MyAppPublisher "AoniBackup"
#define MyAppURL "https://ideaworks.com.ar/software/aonibackup/"
#define MyAppExeName "AoniBackup.exe"
#define MyCliExeName "aoni.exe"

[Setup]
AppId={{B4E7F1C2-9A3D-4F6B-8C21-5A0D9E7C4B12}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
PrivilegesRequired=admin
; The uninstaller intentionally cleans the running admin's HKCU/localappdata when asked to.
UsedUserAreasWarning=no
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
LicenseFile=..\LICENSE
SetupIconFile=..\assets\aoni.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName} {#MyAppVersion}
OutputDir=..\dist
OutputBaseFilename=AoniBackup-{#MyAppVersion}-Setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "autostart"; Description: "Mostrar AoniBackup en la bandeja al iniciar sesión"; GroupDescription: "Opciones de inicio:"

[Files]
Source: "..\build\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\{#MyCliExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\restic.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD_PARTY_LICENSES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\Desinstalar {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Registry]
; Service mode: the unprivileged tray monitor starts for every user who logs on.
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "AoniBackupMonitor"; ValueData: """{app}\{#MyAppExeName}"" --monitor"; Tasks: autostart; Flags: uninsdeletevalue; Check: IsServiceMode
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "AoniBackupMonitor"; Flags: deletevalue; Check: not IsServiceMode

[Run]
Filename: "{app}\{#MyCliExeName}"; Parameters: "service-install"; StatusMsg: "Instalando e iniciando el servicio AoniBackupService..."; Flags: runhidden waituntilterminated; Check: IsServiceMode
Filename: "{app}\{#MyCliExeName}"; Parameters: "service-uninstall"; StatusMsg: "Configurando modo aplicación..."; Flags: runhidden waituntilterminated; Check: not IsServiceMode
; Run as the logged-on user (not the elevating admin).
Filename: "{app}\{#MyAppExeName}"; Parameters: "--enable-autostart"; Flags: runasoriginaluser runhidden waituntilterminated; Tasks: autostart; Check: not IsServiceMode
Filename: "{app}\{#MyAppExeName}"; Parameters: "--monitor"; Flags: runasoriginaluser nowait; Tasks: autostart; Check: IsServiceMode
Filename: "{app}\{#MyAppExeName}"; Description: "Iniciar {#MyAppName}"; Flags: nowait postinstall skipifsilent; Check: IsServiceMode
Filename: "{app}\{#MyAppExeName}"; Description: "Iniciar {#MyAppName}"; Flags: nowait postinstall skipifsilent runasoriginaluser; Check: not IsServiceMode

[UninstallRun]
Filename: "{app}\{#MyCliExeName}"; Parameters: "service-uninstall"; RunOnceId: "UninstallAoniService"; Flags: runhidden waituntilterminated

[Code]
var
  ModePage: TInputOptionWizardPage;
  IsUpgrade: Boolean;
  HasExplicitModeSwitch: Boolean;

function HasCmdSwitch(const SwitchName: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
  begin
    if CompareText(ParamStr(I), SwitchName) = 0 then
    begin
      Result := True;
      Exit;
    end;
  end;
end;

function IsExistingInstall: Boolean;
begin
  Result := RegKeyExists(
    HKLM,
    'Software\Microsoft\Windows\CurrentVersion\Uninstall\{B4E7F1C2-9A3D-4F6B-8C21-5A0D9E7C4B12}_is1'
  );
end;

function IsServiceCurrentlyInstalled: Boolean;
var
  ResultCode: Integer;
begin
  Result := Exec(
    ExpandConstant('{sys}\sc.exe'),
    'query AoniBackupService',
    '',
    SW_HIDE,
    ewWaitUntilTerminated,
    ResultCode
  ) and (ResultCode = 0);
end;

procedure InitializeWizard;
begin
  IsUpgrade := IsExistingInstall;
  HasExplicitModeSwitch := HasCmdSwitch('/APPMODE') or HasCmdSwitch('/SERVICEMODE');

  ModePage := CreateInputOptionPage(
    wpSelectDir,
    'Modo de ejecución',
    'Elegí cómo querés que AoniBackup ejecute los respaldos programados.',
    'Podés cambiar este modo en cualquier momento desde el menú "Servicio" dentro de AoniBackup.',
    True,
    False
  );
  ModePage.Add('Servicio de Windows (recomendado) — Respaldos sin sesión iniciada y VSS automático sin UAC');
  ModePage.Add('Modo Aplicación — Corre en la bandeja del sistema al iniciar sesión');

  if HasCmdSwitch('/APPMODE') then
    ModePage.SelectedValueIndex := 1
  else if HasCmdSwitch('/SERVICEMODE') then
    ModePage.SelectedValueIndex := 0
  else if IsUpgrade then
  begin
    if IsServiceCurrentlyInstalled then
      ModePage.SelectedValueIndex := 0
    else
      ModePage.SelectedValueIndex := 1;
  end
  else
    ModePage.SelectedValueIndex := 0;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (ModePage <> nil) and (PageID = ModePage.ID) and IsUpgrade and (not HasExplicitModeSwitch);
end;

function IsServiceMode: Boolean;
begin
  Result := (ModePage = nil) or (ModePage.SelectedValueIndex = 0);
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
var
  ModeText: String;
begin
  Result := '';
  if MemoDirInfo <> '' then
    Result := Result + MemoDirInfo + NewLine + NewLine;

  if IsServiceMode then
    ModeText := 'Servicio de Windows (AoniBackupService)'
  else
    ModeText := 'Modo Aplicación (bandeja del sistema)';

  if IsUpgrade and (not HasExplicitModeSwitch) then
    ModeText := ModeText + ' — se mantiene el modo actual';

  Result := Result + 'Modo de ejecución:' + NewLine + Space + ModeText + NewLine + NewLine;

  if MemoGroupInfo <> '' then
    Result := Result + MemoGroupInfo + NewLine + NewLine;
  if MemoTasksInfo <> '' then
    Result := Result + MemoTasksInfo + NewLine;
end;

procedure StopRunningInstances;
var
  ResultCode: Integer;
begin
  { Stop Windows Service if running so binaries can be replaced or removed cleanly }
  { "net stop" waits until the service has really ended, a running backup included; "sc stop" does not }
  Exec(ExpandConstant('{sys}\net.exe'), 'stop AoniBackupService /y', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);

  { Close tray GUI if running (WM_CLOSE only minimizes to tray) }
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM {#MyAppExeName}', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopRunningInstances;
  Result := '';
end;

function HasServiceKeys(const ProgramDataDir: String): Boolean;
var
  FindRec: TFindRec;
begin
  Result := FindFirst(ProgramDataDir + '\keys\*.key', FindRec);
  if Result then
    FindClose(FindRec);
end;

{ The keys of service mode live only in this folder: without them and without the Recovery Key
  the backups cannot be decrypted. Database and keys go together, one is useless without the other. }
function ConfirmServiceDataRemoval(const ProgramDataDir: String): Boolean;
begin
  Result := (not HasServiceKeys(ProgramDataDir)) or (MsgBox(
    'ATENCIÓN: esa configuración incluye las claves de cifrado de tus respaldos.' + #13#10#13#10 +
    'Si las borrás y no tenés guardada la Recovery Key de cada destino, NADIE va a poder ' +
    'restaurar esos respaldos, aunque los archivos sigan en el disco.' + #13#10#13#10 +
    '¿Confirmás que guardaste todas las Recovery Keys y querés borrar también las claves?' + #13#10 +
    '(Si elegís No, las claves y la configuración del servicio quedan en ' + ProgramDataDir + ')',
    mbCriticalError,
    MB_YESNO or MB_DEFBUTTON2
  ) = IDYES);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  LocalDataDir: String;
  ProgramDataDir: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    StopRunningInstances;
  end
  else if CurUninstallStep = usPostUninstall then
  begin
    if not UninstallSilent then
    begin
      if MsgBox(
        '¿Querés eliminar también la base de datos y la configuración local de AoniBackup?' + #13#10 +
        '(Esto NO borra tus archivos respaldados en los destinos.)',
        mbConfirmation,
        MB_YESNO or MB_DEFBUTTON2
      ) = IDYES then
      begin
        LocalDataDir := ExpandConstant('{localappdata}\AoniBackup');
        ProgramDataDir := ExpandConstant('{commonappdata}\AoniBackup');
        if DirExists(LocalDataDir) then
          DelTree(LocalDataDir, True, True, True);
        if DirExists(ProgramDataDir) and ConfirmServiceDataRemoval(ProgramDataDir) then
          DelTree(ProgramDataDir, True, True, True);
        RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\AoniBackup');
      end;
    end;
  end;
end;
