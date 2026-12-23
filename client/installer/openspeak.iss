; Installer of the Windows client. Built by scripts\build-installer.ps1, which passes Version,
; Source (the folder with everything to install) and Root (the repository), and Sign when a
; certificate is set up.
#ifndef Version
  #error Build this with scripts\build-installer.ps1
#endif
#ifdef Sign
  #define SignFlag "sign"
#else
  #define SignFlag ""
#endif

[Setup]
; Never change: Windows knows the installation by it, and updates need it.
AppId={{7B6E9658-7821-4A0A-BEC3-DF2B611B2FB3}
AppName=OpenSpeak
AppVersion={#Version}
AppVerName=OpenSpeak {#Version}
AppPublisher=OpenSpeak
VersionInfoVersion={#Version}.0
VersionInfoProductName=OpenSpeak
; For all users by default, into Program Files and with the firewall rule. That needs administrator
; rights, for updates, too. "Only for me" needs none. Updates keep what the first installation chose.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog commandline
DefaultDirName={autopf}\OpenSpeak
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
WizardStyle=modern
SetupIconFile={#Root}\client\app\openspeak.ico
UninstallDisplayIcon={app}\openspeak.exe
UninstallDisplayName=OpenSpeak
OutputBaseFilename=OpenSpeak-Setup-{#Version}
Compression=lzma2/max
SolidCompression=yes
; Asks to close a running OpenSpeak before replacing it.
CloseApplications=yes
RestartApplications=no
#ifdef Sign
SignTool=openspeak
SignedUninstaller=yes
#endif

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

[CustomMessages]
en.Firewall=Allowing OpenSpeak through the Windows Firewall...
de.Firewall=OpenSpeak in der Windows-Firewall freigeben...
en.DeleteSettings=Also delete your OpenSpeak settings, logs, saved servers and profiles?%n%nServers know you by your profile. Without it, you lose your name and your rights there, and only an exported profile brings them back.
de.DeleteSettings=Auch deine OpenSpeak-Einstellungen, Protokolle, gespeicherten Server und Profile löschen?%n%nServer erkennen dich an deinem Profil. Ohne es verlierst du dort deinen Namen und deine Rechte, und nur ein exportiertes Profil bringt sie zurück.

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

; An update must not leave libraries of the version before behind. Qt looks through its folders for
; plugins and stops at the first one it cannot load: with tls\qopensslbackend.dll from 0.1.28, newer
; versions had no encryption for the search for updates. Only names that are ours, as OpenSpeak may
; have been installed into a folder with other things.
[InstallDelete]
Type: files; Name: "{app}\Qt6*.dll"
Type: files; Name: "{app}\avcodec-*.dll"
Type: files; Name: "{app}\avformat-*.dll"
Type: files; Name: "{app}\avutil-*.dll"
Type: files; Name: "{app}\swresample-*.dll"
Type: files; Name: "{app}\swscale-*.dll"
Type: files; Name: "{app}\generic\*.dll"
Type: files; Name: "{app}\iconengines\*.dll"
Type: files; Name: "{app}\imageformats\*.dll"
Type: files; Name: "{app}\multimedia\*.dll"
Type: files; Name: "{app}\networkinformation\*.dll"
Type: files; Name: "{app}\platforms\*.dll"
Type: files; Name: "{app}\styles\*.dll"
Type: files; Name: "{app}\tls\*.dll"

[Files]
Source: "{#Source}\openspeak.exe"; DestDir: "{app}"; Flags: ignoreversion {#SignFlag}
Source: "{#Source}\*"; Excludes: "\openspeak.exe"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\OpenSpeak"; Filename: "{app}\openspeak.exe"
Name: "{autodesktop}\OpenSpeak"; Filename: "{app}\openspeak.exe"; Tasks: desktopicon

[Registry]
; /NOUPDATECHECK: the IT of a company brings updates, not OpenSpeak itself.
Root: HKA; Subkey: "Software\OpenSpeak\Policy"; ValueType: dword; ValueName: "NoUpdateCheck"; ValueData: 1; Flags: uninsdeletekey; Check: HasSwitch('/NOUPDATECHECK')
; Links like openspeak://voice.example.org open OpenSpeak, which joins that server.
Root: HKA; Subkey: "Software\Classes\openspeak"; ValueType: string; ValueName: ""; ValueData: "URL:OpenSpeak"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\openspeak"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKA; Subkey: "Software\Classes\openspeak\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\openspeak.exe"",0"
Root: HKA; Subkey: "Software\Classes\openspeak\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\openspeak.exe"" ""%1"""

[Run]
; Without the rule, other computers in the network cannot reach OpenSpeak directly, for
; example to send files. Removed first, so that updates do not add it twice.
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""OpenSpeak"" program=""{app}\openspeak.exe"""; Flags: runhidden; Check: IsAdminInstallMode
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""OpenSpeak"" dir=in action=allow protocol=udp program=""{app}\openspeak.exe"" enable=yes"; StatusMsg: "{cm:Firewall}"; Flags: runhidden; Check: IsAdminInstallMode
Filename: "{app}\openspeak.exe"; Description: "{cm:LaunchProgram,OpenSpeak}"; Flags: nowait postinstall skipifsilent runasoriginaluser
; /RESTARTAPP: OpenSpeak updated itself and comes back afterwards.
Filename: "{app}\openspeak.exe"; Flags: nowait runasoriginaluser; Check: HasSwitch('/RESTARTAPP')

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""OpenSpeak"" program=""{app}\openspeak.exe"""; Flags: runhidden; RunOnceId: "Firewall"; Check: IsAdminInstallMode

[Code]
function HasSwitch(Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), Name) = 0 then
      Result := True;
end;

// An update keeps what was chosen at the first installation, such as the desktop icon,
// without asking again.
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = wpSelectTasks) and (WizardForm.PrevAppDir <> '');
end;

// Settings stay for a later installation, unless the person wants them gone. With the rights of
// somebody else, this sees the settings of that account: usually none, so nothing is asked.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usPostUninstall) and not UninstallSilent
    and RegKeyExists(HKEY_CURRENT_USER, 'Software\OpenSpeak') then
    if MsgBox(CustomMessage('DeleteSettings'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
    begin
      RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\OpenSpeak');
      // Logs and crash reports, but never the program, which another account may still have there.
      DelTree(ExpandConstant('{localappdata}\OpenSpeak\logs'), True, True, True);
      RemoveDir(ExpandConstant('{localappdata}\OpenSpeak'));
      // Installers that were downloaded.
      DelTree(ExpandConstant('{%TEMP}\OpenSpeak'), True, True, True);
    end;
end;
