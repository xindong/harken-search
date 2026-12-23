
; Aris 专业音效管理器 - Inno Setup 安装脚本

; 编译说明：
; 1. 下载并安装 Inno Setup: https://jrsoftware.org/isdl.php
; 2. 用 Inno Setup Compiler 打开此文件
; 3. 修改下面的版本号和源目录路径
; 4. 点击 "Build" -> "Compile" 生成安装包

;
; 版本说明：
; - 当前脚本默认打包 "build_dbg\Release" 目录（开发版，最新代码）
; - 如需打包其他版本，请修改下面的 #define SourceDir
; - 版本号请与代码中的 SOUNDMANAGER_VERSION_STRING 保持一致

#define MyAppName "Harken Search"
#ifndef MyAppVersion
#define MyAppVersion "1.0.48"
#endif
#define MyAppPublisher "Harken Search"
#define MyAppURL "https://harkensearch.xd.com/"
#define MyAppExeName "HarkenSearch.exe"
#define MyAppId "{{31B6E215-3D2B-43EA-88C8-72D73ABC9A0C}}"

; 打包源目录配置

; 根据你要打包的版本，修改下面的路径：
;
; 默认打包源：开发版（最新版本，带诊断功能）：
;   "..\build_dbg\Release" - 开发版（推荐，最新代码，带诊断）
;
; 用户版（正式发布用，已关闭诊断、安全加固）：
;   "..\release"             - 发布目录（包含完整的 exe + 所有 DLL）
;   "..\build_user\Release" - 用户版构建目录（如果 DLL 已复制到此目录）
;
; Debug版（调试用，不推荐打包）：
;   "..\build_dbg\Debug"   - Debug版（调试用）
;
; 注意：确保源目录中包含以下文件：
;   - HarkenSearch.exe
;   - WebView2Loader.dll
;   - rlottie.dll, rlottie-image-loader.dll（可选，如果不需要动画功能）

; Inno Setup 从脚本文件所在目录解析相对路径。
; 如果从 installer 目录编译，使用 "..\build_dbg\Release"
; 如果从项目根目录编译，使用 "build_dbg\Release"
; 当前配置：从 installer 目录编译（推荐）
; Release 构建目录（packer.py 会往这里写入 harken_features.json + .sig）
#ifndef SourceDir
#define SourceDir "..\build_final\Release"
#endif

#ifndef OutputDir
#define OutputDir "..\installer\output"
#endif

[Setup]
; 基本信息
AppId={#MyAppId}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
; The distinct Harken AppId already separates legacy Aris installs. Reuse the
; current Harken directory so an upgrade does not create a second installation.
UsePreviousAppDir=yes
CloseApplications=no
RestartApplications=no
AllowNoIcons=yes
LanguageDetectionMethod=uilanguage
ShowLanguageDialog=no
UsePreviousLanguage=no
OutputDir={#OutputDir}
OutputBaseFilename=HarkenSearch_Setup_v{#MyAppVersion}
SetupIconFile=..\HarkenSearch.ico
Compression=lzma2/ultra
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesInstallIn64BitMode=x64compatible
UsedUserAreasWarning=no
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName}

; 安装包视觉设计
; 注意：Inno Setup 6.7.1 不再提供默认的 compiler: 图片文件
; 如果需要自定义图片，取消下面两行并指定路径：
; WizardImageFile=..\installer\wizard-large.bmp
; WizardSmallImageFile=..\installer\wizard-small.bmp
; 如果不设置，Inno Setup 会使用默认的现代样式（推荐）

[Languages]
; 按 Windows 显示语言选择；未支持的语言回退到第一项英文。
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "chinesesimp"; MessagesFile: "Languages\ChineseSimplified.isl"

[CustomMessages]
english.CurrentInstallBusy=Harken Search or its updater is still running, or files in this installation cannot be replaced. Please fully exit Harken Search (including its tray icon), wait for any update to finish, then retry. No installation files have been changed.
chinesesimp.CurrentInstallBusy=Harken Search 或更新程序尚未退出，或当前安装文件无法替换。请完全退出 Harken Search（包括托盘图标），等待正在进行的更新结束后重试。本次尚未替换安装文件。
english.PostInstallLaunchFailed=Harken Search is installed. Please run it manually as administrator.
chinesesimp.PostInstallLaunchFailed=Harken Search 已安装。请手动以管理员身份运行。
english.EulaTitle=Installation and Use License Agreement
chinesesimp.EulaTitle=软件安装及使用许可协议
english.EulaDescription=Read the agreement below, then select the checkbox to agree.
chinesesimp.EulaDescription=请阅读以下协议正文，然后勾选同意。
english.EulaConsent=I agree to the Installation and Use License Agreement
chinesesimp.EulaConsent=我同意软件安装及使用许可协议
english.PrivacyTitle=Privacy Policy
chinesesimp.PrivacyTitle=隐私政策
english.PrivacyDescription=Read the privacy policy below, then select the checkbox to agree.
chinesesimp.PrivacyDescription=请阅读以下隐私政策正文，然后勾选同意。
english.PrivacyConsent=I agree to the Privacy Policy
chinesesimp.PrivacyConsent=我同意隐私政策
english.LegalLoadFailed=The %1 could not be loaded. Setup cannot continue.
chinesesimp.LegalLoadFailed=无法读取%1正文，无法继续安装。
english.LegalConsentRequired=You must agree to the %1 before continuing.
chinesesimp.LegalConsentRequired=必须同意%1后才能继续安装。
english.ConsentOnlyDescription=Agree to both documents to authorize one silent installation on this PC, with this Windows account, within 30 minutes.
chinesesimp.ConsentOnlyDescription=同意两份文件后，可用此 Windows 账号在本机静默安装一次，30 分钟内有效。
english.ConsentOnlySave=Save consent
chinesesimp.ConsentOnlySave=保存同意
english.ConsentOnlySaved=Consent saved. No software was installed.
chinesesimp.ConsentOnlySaved=同意记录已保存，未安装软件。
english.ConsentOnlyUnavailable=Consent could not be saved. Run Setup interactively, or sign in to Windows with the administrator account you are using to run Setup and try again.
chinesesimp.ConsentOnlyUnavailable=无法保存同意记录。请直接交互安装，或登录运行安装器的管理员账号后重试。
english.LegacyRunning=Harken Search or an older version is running. Please close it before installing. Setup will not forcibly close programs or silently uninstall them.
chinesesimp.LegacyRunning=检测到 Harken Search 或旧版程序正在运行。请先退出后再安装。本次不会强行关闭正在运行的程序，也不会静默卸载。
english.LegacyStillRegistered=The old version could not be uninstalled: its uninstall entry still exists. Setup has stopped to avoid an incomplete installation.
chinesesimp.LegacyStillRegistered=卸载旧版本失败：卸载项仍在。已停止安装，以免留下半装状态。
english.LegacyUninstallFailed=The old version could not be uninstalled. Setup has stopped to avoid an incomplete installation. Please uninstall the old version manually and try again.
chinesesimp.LegacyUninstallFailed=卸载旧版本失败。已停止安装，以免留下半装状态。请手动卸载旧版后再试。
english.WebViewMissing=WebView2 Runtime was not detected.%nHarken Search needs WebView2 Runtime to run correctly.%n%nContinue installing? You can download WebView2 Runtime from Microsoft's website afterwards.
chinesesimp.WebViewMissing=检测到系统未安装 WebView2 运行时。%nHarken Search 需要 WebView2 运行时才能正常运行。%n%n是否继续安装？您可以在安装后从微软官网下载 WebView2 运行时。
english.ContextMenuTask=Add context menu: Scan this folder with Harken Search
chinesesimp.ContextMenuTask=添加右键菜单：使用 Harken Search 扫描此目录
english.IntegrationOptions=Integration options
chinesesimp.IntegrationOptions=集成选项
english.ScanDirectory=Scan this folder with Harken Search
chinesesimp.ScanDirectory=使用 Harken Search 扫描此目录
english.DeleteUserData=Delete Harken Search user settings and authorization records?%n%nIf deleted, you will need to request authorization again after reinstalling.
chinesesimp.DeleteUserData=是否删除 Harken Search 的用户配置文件和授权记录？%n%n删除后，重新安装时将需要重新申请授权。

[Code]
type
  TInstallerTokenUser = record
    Sid: LongWord;
    Attributes: LongWord;
    SidStorage: array [0..67] of Byte;
  end;
  TInstallerFileTime = record
    LowPart: LongWord;
    HighPart: LongWord;
  end;

const
  LegacyUninstallKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{A8B3C9D1-E4F5-4A6B-8C9D-0E1F2A3B4C5D}_is1';
  LegacyUninstallKeyWow = 'SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\{A8B3C9D1-E4F5-4A6B-8C9D-0E1F2A3B4C5D}_is1';
  InstallerConsentKey = 'SOFTWARE\HarkenSearch\InstallerConsent';
  WebView2RuntimeKey = 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';
  ConsentLifetimeSeconds = 30 * 60;

var
  TrustedLegacyStagedExe: String;
  EulaPage: TWizardPage;
  PrivacyPage: TWizardPage;
  EulaMemo: TNewMemo;
  PrivacyMemo: TNewMemo;
  EulaCheck: TNewCheckBox;
  PrivacyCheck: TNewCheckBox;
  LegalText: String;
  EulaLoaded: Boolean;
  PrivacyLoaded: Boolean;
  SetupCompleted: Boolean;
  FinishedLaunchIndex: Integer;
  ConsentOnly: Boolean;
  ConsentOnlySaved: Boolean;
  ConsentFingerprint: String;

function CloseHandle(hObject: LongInt): BOOL;
  external 'CloseHandle@kernel32.dll stdcall';
function GetCurrentProcess: LongInt;
  external 'GetCurrentProcess@kernel32.dll stdcall';
function OpenProcess(DesiredAccess: Cardinal; InheritHandle: BOOL; ProcessId: Cardinal): LongInt;
  external 'OpenProcess@kernel32.dll stdcall';
function OpenProcessToken(ProcessHandle: LongInt; DesiredAccess: Cardinal; var TokenHandle: LongInt): BOOL;
  external 'OpenProcessToken@advapi32.dll stdcall';
function GetTokenInformation(TokenHandle: LongInt; TokenInformationClass: Integer;
  var Information: TInstallerTokenUser; InformationLength: Cardinal; var ReturnLength: Cardinal): BOOL;
  external 'GetTokenInformation@advapi32.dll stdcall';
function ConvertSidToStringSidW(Sid: LongWord; var StringSid: LongWord): BOOL;
  external 'ConvertSidToStringSidW@advapi32.dll stdcall';
function LocalFree(Memory: LongWord): LongWord;
  external 'LocalFree@kernel32.dll stdcall';
function lstrlenW(Text: LongWord): Integer;
  external 'lstrlenW@kernel32.dll stdcall';
function lstrcpynW(Buffer: String; Text: LongWord; MaxChars: Integer): LongWord;
  external 'lstrcpynW@kernel32.dll stdcall';
function GetShellWindow: HWND;
  external 'GetShellWindow@user32.dll stdcall';
function GetWindowThreadProcessId(Window: HWND; var ProcessId: Cardinal): Cardinal;
  external 'GetWindowThreadProcessId@user32.dll stdcall';
procedure GetSystemTimeAsFileTime(var Time: TInstallerFileTime);
  external 'GetSystemTimeAsFileTime@kernel32.dll stdcall';

function ProcessUserSid(ProcessHandle: LongInt): String;
var
  Token: LongInt;
  UserInfo: TInstallerTokenUser;
  Bytes: Cardinal;
  SidText: LongWord;
  CharCount: Integer;
begin
  Result := '';
  if not OpenProcessToken(ProcessHandle, $0008, Token) then
    Exit;
  try
    if not GetTokenInformation(Token, 1, UserInfo, SizeOf(UserInfo), Bytes) then
      Exit;
    if not ConvertSidToStringSidW(UserInfo.Sid, SidText) then
      Exit;
    try
      CharCount := lstrlenW(SidText);
      if CharCount <= 0 then
        Exit;
      SetLength(Result, CharCount);
      lstrcpynW(Result, SidText, CharCount + 1);
    finally
      LocalFree(SidText);
    end;
  finally
    CloseHandle(Token);
  end;
end;

function InstallerConsentUser: String;
begin
  Result := '';
  if IsWin64 and IsAdminInstallMode and IsAdmin then
    Result := ProcessUserSid(GetCurrentProcess);
end;

function IsDesktopUser(const UserSid: String): Boolean;
var
  DesktopWindow: HWND;
  DesktopProcess: LongInt;
  DesktopProcessId: Cardinal;
begin
  Result := False;
  DesktopWindow := GetShellWindow;
  if (UserSid = '') or (DesktopWindow = 0) then
    Exit;
  if GetWindowThreadProcessId(DesktopWindow, DesktopProcessId) = 0 then
    Exit;
  DesktopProcess := OpenProcess($1000, False, DesktopProcessId);
  if DesktopProcess = 0 then
    Exit;
  try
    Result := ProcessUserSid(DesktopProcess) = UserSid;
  finally
    CloseHandle(DesktopProcess);
  end;
end;

function InstallerConsentTime: Int64;
var
  Time: TInstallerFileTime;
begin
  GetSystemTimeAsFileTime(Time);
  Result := ((Int64(Time.HighPart) * 4294967296 + Time.LowPart) div 10000000) - 11644473600;
end;

function LoadUtf8LegalText(const FileName: String; var Text: String): Boolean;
var
  Lines: TArrayOfString;
  I: Integer;
begin
  Text := '';
  Result := LoadStringsFromFile(FileName, Lines);
  if not Result then
    exit;
  for I := 0 to GetArrayLength(Lines) - 1 do
  begin
    if I > 0 then
      Text := Text + #13#10;
    Text := Text + Lines[I];
  end;
  Result := Trim(Text) <> '';
end;

procedure AddLegalPageControls(Page: TWizardPage; const CheckCaption: String;
  var MemoControl: TNewMemo; var CheckControl: TNewCheckBox);
begin
  MemoControl := TNewMemo.Create(Page.Surface);
  MemoControl.Parent := Page.Surface;
  MemoControl.Left := ScaleX(0);
  MemoControl.Top := ScaleY(0);
  MemoControl.Width := Page.SurfaceWidth;
  MemoControl.Height := ScaleY(250);
  MemoControl.ScrollBars := ssVertical;
  MemoControl.ReadOnly := True;
  MemoControl.WordWrap := True;
  MemoControl.TabOrder := 0;

  CheckControl := TNewCheckBox.Create(Page.Surface);
  CheckControl.Parent := Page.Surface;
  CheckControl.Left := ScaleX(0);
  CheckControl.Top := MemoControl.Top + MemoControl.Height + ScaleY(12);
  CheckControl.Width := Page.SurfaceWidth;
  CheckControl.Height := ScaleY(24);
  CheckControl.Caption := CheckCaption;
  CheckControl.Checked := False;
  CheckControl.TabOrder := 1;
end;

function LegalDocumentFileName(const BaseName: String): String;
begin
  if ActiveLanguage = 'chinesesimp' then
    Result := BaseName + '.md'
  else
    Result := BaseName + '.en.md';
end;

function LegalPath(const BaseName: String): String;
var
  FileName: String;
begin
  FileName := LegalDocumentFileName(BaseName);
  Result := AddBackslash(ExpandConstant('{tmp}')) + FileName;
  if not FileExists(Result) then
    ExtractTemporaryFile(FileName);
end;

function InstallerConsentFingerprint: String;
var
  EulaHash, PrivacyHash, SetupHash: String;
begin
  if ConsentFingerprint = '' then
  begin
    EulaHash := GetSHA256OfFile(LegalPath('EULA'));
    PrivacyHash := GetSHA256OfFile(LegalPath('PRIVACY_POLICY'));
    SetupHash := GetSHA256OfFile(ExpandConstant('{srcexe}'));
    if (Length(EulaHash) <> 64) or (Length(PrivacyHash) <> 64) or
      (Length(SetupHash) <> 64) then
      RaiseException('Installer consent could not identify both documents and the package.');
    ConsentFingerprint := 'v1|machine|{#MyAppVersion}|' + ActiveLanguage + '|' +
      EulaHash + '|' + PrivacyHash + '|' + SetupHash + '|';
  end;
  Result := ConsentFingerprint;
end;

function ReadInstallerConsent(var ConsentUserSid, Receipt: String): Boolean;
var
  Fingerprint: String;
  AcceptedAt, CurrentTime: Int64;
begin
  Result := False;
  ConsentUserSid := InstallerConsentUser;
  if not IsDesktopUser(ConsentUserSid) then
    Exit;
  if not RegQueryStringValue(HKLM64, InstallerConsentKey, ConsentUserSid, Receipt) then
    Exit;
  try
    Fingerprint := InstallerConsentFingerprint;
    if Copy(Receipt, 1, Length(Fingerprint)) <> Fingerprint then
      Exit;
    AcceptedAt := StrToInt64Def(Copy(Receipt, Length(Fingerprint) + 1, MaxInt), 0);
    CurrentTime := InstallerConsentTime;
    Result := (AcceptedAt > 0) and (AcceptedAt <= CurrentTime) and
      (CurrentTime - AcceptedAt < ConsentLifetimeSeconds);
  except
    Log('Installer consent could not be verified: ' + GetExceptionMessage);
  end;
end;

function RecordInstallerConsent: Boolean;
var
  ConsentUserSid, Receipt: String;
begin
  Result := False;
  if not ConsentOnly or WizardSilent then
    Exit;
  ConsentUserSid := InstallerConsentUser;
  if not IsDesktopUser(ConsentUserSid) then
    Exit;
  try
    Receipt := InstallerConsentFingerprint + IntToStr(InstallerConsentTime);
    Result := RegWriteStringValue(HKLM64, InstallerConsentKey, ConsentUserSid, Receipt);
    if Result then
      Log('Installer consent saved by the signed-in user: ' + Receipt);
  except
    Log('Installer consent could not be saved: ' + GetExceptionMessage);
  end;
end;

function ConsumeInstallerConsent: Boolean;
var
  ConsentUserSid, Receipt: String;
begin
  Result := False;
  if not ReadInstallerConsent(ConsentUserSid, Receipt) then
    Exit;
  Result := RegDeleteValue(HKLM64, InstallerConsentKey, ConsentUserSid);
  if Result then
    Log('Installer consent consumed: ' + Receipt);
end;

procedure InitializeWizard;
var
  PrivacyDescription: String;
begin
  FinishedLaunchIndex := -1;
  if WizardSilent then
    Exit;

  EulaPage := CreateCustomPage(wpWelcome,
    CustomMessage('EulaTitle'), CustomMessage('EulaDescription'));
  AddLegalPageControls(EulaPage, CustomMessage('EulaConsent'), EulaMemo, EulaCheck);
  EulaLoaded := LoadUtf8LegalText(LegalPath('EULA'), LegalText);
  if EulaLoaded then
    EulaMemo.Text := LegalText
  else
    EulaMemo.Text := FmtMessage(CustomMessage('LegalLoadFailed'), [CustomMessage('EulaTitle')]);

  PrivacyDescription := CustomMessage('PrivacyDescription');
  if ConsentOnly then
    PrivacyDescription := CustomMessage('ConsentOnlyDescription');
  PrivacyPage := CreateCustomPage(EulaPage.ID,
    CustomMessage('PrivacyTitle'), PrivacyDescription);
  AddLegalPageControls(PrivacyPage, CustomMessage('PrivacyConsent'), PrivacyMemo, PrivacyCheck);
  PrivacyLoaded := LoadUtf8LegalText(LegalPath('PRIVACY_POLICY'), LegalText);
  if PrivacyLoaded then
    PrivacyMemo.Text := LegalText
  else
    PrivacyMemo.Text := FmtMessage(CustomMessage('LegalLoadFailed'), [CustomMessage('PrivacyTitle')]);
end;

procedure LaunchInstalledHarken;
var
  ErrorCode: Integer;
begin
  try
    if ShellExecAsOriginalUser('runas', ExpandConstant('{app}\{#MyAppExeName}'),
      '', ExpandConstant('{app}'), SW_SHOWNORMAL, ewNoWait, ErrorCode) then
      Exit;
    Log('Post-install launch did not start: ' + IntToStr(ErrorCode));
  except
    Log('Post-install launch did not start: ' + GetExceptionMessage);
  end;
  MsgBox(CustomMessage('PostInstallLaunchFailed'), mbInformation, MB_OK);
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if ConsentOnly and (PrivacyPage <> nil) and (CurPageID = PrivacyPage.ID) then
    WizardForm.NextButton.Caption := CustomMessage('ConsentOnlySave');
  if (CurPageID = wpFinished) and SetupCompleted and not WizardSilent and
    not WizardForm.YesRadio.Visible and (FinishedLaunchIndex < 0) then
  begin
    FinishedLaunchIndex := WizardForm.RunList.AddCheckBox(
      FmtMessage(CustomMessage('LaunchProgram'), ['{#MyAppName}']), '',
      0, True, True, False, False, nil);
    WizardForm.RunList.Visible := True;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  LaunchRequested: Boolean;
begin
  Result := True;
  if (CurPageID = wpFinished) and (FinishedLaunchIndex >= 0) and not WizardSilent then
  begin
    LaunchRequested := WizardForm.RunList.Checked[FinishedLaunchIndex];
    WizardForm.RunList.Items.Delete(FinishedLaunchIndex);
    FinishedLaunchIndex := -1;
    if LaunchRequested then
      LaunchInstalledHarken;
    Exit;
  end;
  if (EulaPage <> nil) and (CurPageID = EulaPage.ID) then
  begin
    if not EulaLoaded then
    begin
      MsgBox(FmtMessage(CustomMessage('LegalLoadFailed'), [CustomMessage('EulaTitle')]), mbError, MB_OK);
      Result := False;
    end
    else if not EulaCheck.Checked then
    begin
      MsgBox(FmtMessage(CustomMessage('LegalConsentRequired'), [CustomMessage('EulaTitle')]), mbError, MB_OK);
      Result := False;
    end;
  end;
  if (PrivacyPage <> nil) and (CurPageID = PrivacyPage.ID) then
  begin
    if not PrivacyLoaded then
    begin
      MsgBox(FmtMessage(CustomMessage('LegalLoadFailed'), [CustomMessage('PrivacyTitle')]), mbError, MB_OK);
      Result := False;
    end
    else if not PrivacyCheck.Checked then
    begin
      MsgBox(FmtMessage(CustomMessage('LegalConsentRequired'), [CustomMessage('PrivacyTitle')]), mbError, MB_OK);
      Result := False;
    end
    else if ConsentOnly then
    begin
      Result := False;
      if not (EulaLoaded and EulaCheck.Checked) or not RecordInstallerConsent then
      begin
        MsgBox(CustomMessage('ConsentOnlyUnavailable'), mbError, MB_OK);
        Exit;
      end;
      ConsentOnlySaved := True;
      MsgBox(CustomMessage('ConsentOnlySaved'), mbInformation, MB_OK);
      WizardForm.Close;
    end;
  end;
end;

procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  if ConsentOnlySaved then
    Confirm := False;
end;

function CreateFileW(lpFileName: String; dwDesiredAccess: Cardinal;
  dwShareMode: Cardinal; lpSecurityAttributes: Cardinal; dwCreationDisposition: Cardinal;
  dwFlagsAndAttributes: Cardinal; hTemplateFile: Cardinal): LongInt;
  external 'CreateFileW@kernel32.dll stdcall';

type
  TInstallFileIdInfo = record
    VolumeSerialLow: Cardinal;
    VolumeSerialHigh: Cardinal;
    FileId0: Cardinal;
    FileId1: Cardinal;
    FileId2: Cardinal;
    FileId3: Cardinal;
  end;

var
  InstallMutationMutexHandle: LongInt;
  InstallMutationMutexOwned: Boolean;

function GetFileInformationByHandleEx(hFile: LongInt;
  FileInformationClass: Integer; var FileInformation: TInstallFileIdInfo;
  dwBufferSize: Cardinal): BOOL;
  external 'GetFileInformationByHandleEx@kernel32.dll stdcall';
function CreateMutexW(lpMutexAttributes: Cardinal; bInitialOwner: BOOL;
  lpName: String): LongInt;
  external 'CreateMutexW@kernel32.dll stdcall';
function WaitForSingleObject(hHandle: LongInt; dwMilliseconds: Cardinal): Cardinal;
  external 'WaitForSingleObject@kernel32.dll stdcall';
function ReleaseMutex(hMutex: LongInt): BOOL;
  external 'ReleaseMutex@kernel32.dll stdcall';

function CardinalHex(Value: Cardinal): String;
var
  I: Integer;
begin
  Result := '';
  for I := 0 to 7 do
  begin
    Result := Copy('0123456789ABCDEF', (Value and $F) + 1, 1) + Result;
    Value := Value shr 4;
  end;
end;

function CardinalBytesHex(Value: Cardinal): String;
var
  I: Integer;
begin
  Result := '';
  for I := 0 to 3 do
  begin
    Result := Result + Copy(CardinalHex(Value and $FF), 7, 2);
    Value := Value shr 8;
  end;
end;

function InstallMutationMutexName(const InstallLocation: String): String;
var
  DirectoryHandle: LongInt;
  Identity: TInstallFileIdInfo;
begin
  Result := '';
  { A first install has no target root yet. Create only the selected directory
    before deriving its identity; no application files have been copied. }
  if not DirExists(InstallLocation) then
    if not ForceDirectories(InstallLocation) then
      Exit;
  DirectoryHandle := CreateFileW(InstallLocation, $80, 7, 0, 3, $02000000, 0);
  if DirectoryHandle = -1 then
    Exit;
  try
    if not GetFileInformationByHandleEx(DirectoryHandle, 18, Identity, 24) then
      Exit;
  finally
    CloseHandle(DirectoryHandle);
  end;
  if ((Identity.VolumeSerialLow = 0) and (Identity.VolumeSerialHigh = 0)) or
     ((Identity.FileId0 = 0) and (Identity.FileId1 = 0) and
      (Identity.FileId2 = 0) and (Identity.FileId3 = 0)) then
    Exit;
  Result := 'Global\HarkenSearchInstallMutation_' +
    CardinalHex(Identity.VolumeSerialHigh) +
    CardinalHex(Identity.VolumeSerialLow) +
    CardinalBytesHex(Identity.FileId0) +
    CardinalBytesHex(Identity.FileId1) +
    CardinalBytesHex(Identity.FileId2) +
    CardinalBytesHex(Identity.FileId3);
end;

procedure ReleaseInstallMutationMutex;
begin
  if InstallMutationMutexOwned then
  begin
    ReleaseMutex(InstallMutationMutexHandle);
    InstallMutationMutexOwned := False;
  end;
  if InstallMutationMutexHandle <> 0 then
  begin
    CloseHandle(InstallMutationMutexHandle);
    InstallMutationMutexHandle := 0;
  end;
end;

function AcquireInstallMutationMutex(const InstallLocation: String): Boolean;
var
  MutexName: String;
  MutexHandle: LongInt;
  WaitResult: Cardinal;
begin
  Result := False;
  if InstallMutationMutexOwned then
  begin
    Result := True;
    Exit;
  end;
  MutexName := InstallMutationMutexName(InstallLocation);
  if MutexName = '' then
    Exit;
  MutexHandle := CreateMutexW(0, False, MutexName);
  if MutexHandle = 0 then
    Exit;
  WaitResult := WaitForSingleObject(MutexHandle, 0);
  if (WaitResult = 0) or (WaitResult = $80) then
  begin
    InstallMutationMutexHandle := MutexHandle;
    InstallMutationMutexOwned := True;
    Result := True;
  end
  else
    CloseHandle(MutexHandle);
end;

function IsFileLocked(const FileName: String): Boolean;
var
  Handle: LongInt;
begin
  Result := False;
  if not FileExists(FileName) then
    Exit;
  { An executable image can still be opened for exclusive READ while running.
    Probe WRITE access too, without writing any bytes, before replacing it. }
  Handle := CreateFileW(FileName, $C0000000, 0, 0, 3, $80, 0);
  if Handle = -1 then
    Result := True
  else
    CloseHandle(Handle);
end;

function LegacyProductIsRunning(const InstallLocation: String): Boolean;
begin
  Result :=
    IsFileLocked(AddBackslash(InstallLocation) + 'HarkenSearch.exe') or
    IsFileLocked(AddBackslash(InstallLocation) + 'HarkenSearchBootstrap.exe') or
    IsFileLocked(AddBackslash(InstallLocation) + 'HarkenSearchProToolsBridge.exe') or
    IsFileLocked(AddBackslash(InstallLocation) + 'Auro.exe') or
    IsFileLocked(AddBackslash(InstallLocation) + 'Aris.exe') or
    IsFileLocked(AddBackslash(InstallLocation) + 'ArisBootstrap.exe');
end;

function IsUserProfileInstallDir(const Dir: String): Boolean;
var
  Candidate: String;
begin
  Candidate := LowerCase(Dir);
  Result :=
    (Pos(LowerCase(ExpandConstant('{localappdata}')), Candidate) = 1) or
    (Pos(LowerCase(ExpandConstant('{userappdata}')), Candidate) = 1);
end;

function QueryLegacyUninstall(RootKey: Integer; const KeyName: String;
  var UninstallString, InstallLocation: String): Boolean;
begin
  Result := RegQueryStringValue(RootKey, KeyName, 'UninstallString', UninstallString);
  if Result then
  begin
    if not RegQueryStringValue(RootKey, KeyName, 'InstallLocation', InstallLocation) then
      InstallLocation := '';
  end;
end;

function FindLegacyUninstall(var UninstallString, InstallLocation: String): Boolean;
begin
  Result :=
    QueryLegacyUninstall(HKLM, LegacyUninstallKey, UninstallString, InstallLocation) or
    QueryLegacyUninstall(HKLM, LegacyUninstallKeyWow, UninstallString, InstallLocation) or
    QueryLegacyUninstall(HKCU, LegacyUninstallKey, UninstallString, InstallLocation) or
    QueryLegacyUninstall(HKCU, LegacyUninstallKeyWow, UninstallString, InstallLocation);
end;

function LegacyUninstallKeyStillPresent: Boolean;
var
  UnusedUninstall, UnusedLocation: String;
begin
  Result := FindLegacyUninstall(UnusedUninstall, UnusedLocation);
end;

procedure SplitUninstallCommand(const UninstallString: String; var ExePath, Params: String);
var
  Text: String;
  CloseQuote: Integer;
begin
  Text := Trim(UninstallString);
  if (Length(Text) > 0) and (Text[1] = '"') then
  begin
    CloseQuote := Pos('"', Copy(Text, 2, Length(Text)));
    if CloseQuote > 0 then
    begin
      ExePath := Copy(Text, 2, CloseQuote - 1);
      Params := Trim(Copy(Text, CloseQuote + 2, Length(Text)));
      Exit;
    end;
  end;
  ExePath := Text;
  Params := '';
end;

{ Runs a console tool and captures its combined stdout/stderr into Output.
  Inno's Exec has no pipe support, so the output is redirected through a file
  in the temp dir. ResultCode receives the tool's exit code (cmd propagates it). }
function ExecAndLogOutput(const FileName, Params, WorkingDir: String;
  ShowCmd: Integer; Wait: TExecWait; var ResultCode: Integer;
  var Output: AnsiString): Boolean;
var
  OutFile: String;
begin
  Result := False;
  Output := '';
  OutFile := AddBackslash(ExpandConstant('{tmp}')) + 'signtool-output.txt';
  DeleteFile(OutFile);
  if not Exec(ExpandConstant('{cmd}'),
    '/C ""' + FileName + '" ' + Params + ' > "' + OutFile + '" 2>&1"',
    WorkingDir, ShowCmd, Wait, ResultCode) then
    Exit;
  Result := LoadStringFromFile(OutFile, Output);
  DeleteFile(OutFile);
end;

{ Extracts the leaf certificate subject from `signtool verify /pa /v` output.
  Only the first "Issued to:" line after the chain header is trusted: the rest
  of the output (including the echoed file path and timestamp blocks) must not
  influence the identity decision. }
function SigntoolLeafSubject(const ToolPath, FilePath: String;
  var Subject: String): Boolean;
var
  RawOutput: AnsiString;
  Output, After, Line: String;
  ResultCode, ChainPos, SubjectPos, LineEnd: Integer;
begin
  Result := False;
  Subject := '';
  if not ExecAndLogOutput(ToolPath, 'verify /pa /v "' + FilePath + '"', '', SW_HIDE,
    ewWaitUntilTerminated, ResultCode, RawOutput) then
    Exit;
  Output := RawOutput;
  if ResultCode <> 0 then
    Exit;
  ChainPos := Pos('Signing Certificate Chain:', Output);
  if ChainPos = 0 then
    Exit;
  After := Copy(Output, ChainPos, Length(Output) - ChainPos + 1);
  SubjectPos := Pos('Issued to:', After);
  if SubjectPos = 0 then
    Exit;
  Line := Copy(After, SubjectPos, Length(After) - SubjectPos + 1);
  LineEnd := Pos(#13#10, Line);
  if LineEnd > 0 then
    Line := Copy(Line, 1, LineEnd - 1);
  Subject := Trim(Copy(Line, Length('Issued to:') + 1, Length(Line)));
  Result := Subject <> '';
end;

function IsTrustedLegacyUninstaller(const ExePath, InstallLocation: String): Boolean;
var
  Name, Expected, ToolPath, StageDir, StageExe, StageDat, Subject: String;
begin
  Result := False;
  TrustedLegacyStagedExe := '';
  if (InstallLocation = '') or IsUserProfileInstallDir(InstallLocation) then
    Exit;
  Name := LowerCase(ExtractFileName(ExePath));
  if Name <> 'unins000.exe' then
    Exit;
  Expected := LowerCase(AddBackslash(InstallLocation) + 'unins000.exe');
  if LowerCase(ExePath) <> Expected then
    Exit;
#if defined(SignToolPath) && defined(TrustedSignerSubject)
  { Verification requires the bundled signtool.exe; if the build did not package
    it, calling ExtractTemporaryFile would raise and abort the whole upgrade. }
  ExtractTemporaryFile('signtool.exe');
  ToolPath := ExpandConstant('{tmp}\signtool.exe');
  if not FileExists(ToolPath) then
    Exit;
  { Verify and later execute a private copy staged in the temp dir: the
    HKCU-provided path can be swapped between verification and execution otherwise. }
  StageDir := AddBackslash(ExpandConstant('{tmp}')) + 'legacy-uninst\';
  if not ForceDirectories(StageDir) then
    Exit;
  StageExe := StageDir + 'unins000.exe';
  StageDat := StageDir + 'unins000.dat';
  if not FileCopy(ExePath, StageExe, False) then
    Exit;
  { The uninstaller loads its data from unins000.dat next to the exe. }
  if not FileExists(AddBackslash(InstallLocation) + 'unins000.dat') then
    Exit;
  if not FileCopy(AddBackslash(InstallLocation) + 'unins000.dat', StageDat, False) then
    Exit;
  if not SigntoolLeafSubject(ToolPath, StageExe, Subject) then
    Exit;
  if Pos('{#TrustedSignerSubject}', Subject) = 0 then
    Exit;
  TrustedLegacyStagedExe := StageExe;
  Result := True;
#else
  { No verification tool shipped in this build: refuse to run the legacy
    uninstaller at all instead of executing an unverified binary. }
  Result := False;
#endif
end;

{ Returns True only when the legacy uninstaller was staged, verified and ran to
  completion. Attempted tells the caller whether a run was tried, so "refused to
  run" no longer blocks the whole upgrade. }
function ExecLegacyUninstaller(const UninstallString, InstallLocation: String;
  var Attempted: Boolean): Boolean;
var
  ExePath, Params: String;
  ResultCode: Integer;
begin
  Result := False;
  Attempted := False;
  SplitUninstallCommand(UninstallString, ExePath, Params);
  if (ExePath = '') or (not IsTrustedLegacyUninstaller(ExePath, InstallLocation)) or (not FileExists(ExePath)) then
    Exit;
  Attempted := True;
  if Params <> '' then
    Params := Params + ' ';
  Params := Params + '/VERYSILENT /NORESTART /SUPPRESSMSGBOXES';
  { Execute the staged copy, not the HKCU-provided path. }
  Result := Exec(TrustedLegacyStagedExe, Params, '', SW_HIDE, ewWaitUntilTerminated, ResultCode) and (ResultCode = 0);
end;

procedure DeleteLegacyStaleFiles(const InstallLocation: String);
var
  Names: array[0..3] of String;
  nameIndex: Integer;
  Target: String;
begin
  if (InstallLocation = '') or (not DirExists(InstallLocation)) then
    Exit;
  if IsUserProfileInstallDir(InstallLocation) then
    Exit;
  Names[0] := 'ArisBootstrapCore.lib';
  Names[1] := 'aris_thesaurus.json';
  Names[2] := 'aura_diagnostics_live.jsonl';
  Names[3] := 'user_actions.log';
  for nameIndex := 0 to 3 do
  begin
    Target := AddBackslash(InstallLocation) + Names[nameIndex];
    if FileExists(Target) then
      DeleteFile(Target);
  end;
  RemoveDir(InstallLocation);
end;

function UninstallLegacyArisIfPresent: Boolean;
var
  UninstallString, InstallLocation: String;
  Attempted: Boolean;
begin
  Result := True;
  if not FindLegacyUninstall(UninstallString, InstallLocation) then
    Exit;
  if LegacyProductIsRunning(InstallLocation) then
  begin
    MsgBox(CustomMessage('LegacyRunning'), mbError, MB_OK);
    Result := False;
    Exit;
  end;
  if ExecLegacyUninstaller(UninstallString, InstallLocation, Attempted) then
  begin
    if LegacyUninstallKeyStillPresent then
    begin
      MsgBox(CustomMessage('LegacyStillRegistered'), mbError, MB_OK);
      Result := False;
      Exit;
    end;
  end
  else if Attempted then
  begin
    MsgBox(CustomMessage('LegacyUninstallFailed'), mbError, MB_OK);
    Result := False;
    Exit;
  end;
  { 校验不过=拒绝执行旧卸载程序，但不阻断安装；残留文件照常清理，
    卸载入口由新安装写入，旧卸载项留给用户在设置里手动处理。 }
  DeleteLegacyStaleFiles(InstallLocation);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if ConsentOnly then
  begin
    Result := CustomMessage('ConsentOnlyUnavailable');
    Exit;
  end;
  if not AcquireInstallMutationMutex(ExpandConstant('{app}')) then
  begin
    Result := CustomMessage('CurrentInstallBusy');
    Exit;
  end;
  if LegacyProductIsRunning(ExpandConstant('{app}')) then
  begin
    ReleaseInstallMutationMutex;
    Result := CustomMessage('CurrentInstallBusy');
    Exit;
  end;
  if WizardSilent and not ConsumeInstallerConsent then
  begin
    ReleaseInstallMutationMutex;
    Log('Silent installation stopped: no matching installer consent remains.');
    Result := CustomMessage('ConsentOnlyUnavailable');
  end;
end;

procedure DeinitializeSetup;
begin
  ReleaseInstallMutationMutex;
end;

function HasSetupParam(const ParamName: String): Boolean; forward;

function HasWebView2RuntimeAt(RegistryRoot: Integer): Boolean;
var
  Version: String;
  PackedVersion: Int64;
begin
  Result := RegQueryStringValue(RegistryRoot, WebView2RuntimeKey, 'pv', Version) and
    StrToVersion(Version, PackedVersion) and (PackedVersion > 0);
end;

function HasWebView2Runtime: Boolean;
begin
  Result := HasWebView2RuntimeAt(HKLM32) or HasWebView2RuntimeAt(HKCU);
end;

function InitializeSetup: Boolean;
var
  ConsentUserSid, Receipt, LegacyCommand, LegacyLocation: String;
begin
  Result := False;
  ConsentOnly := HasSetupParam('/RECORDCONSENT');
  if ConsentOnly and WizardSilent then
  begin
    Log('Consent must be recorded interactively.');
    Exit;
  end;
  if ConsentOnly then
  begin
    Result := IsDesktopUser(InstallerConsentUser);
    if not Result then
      MsgBox(CustomMessage('ConsentOnlyUnavailable'), mbError, MB_OK);
    Exit;
  end;
  if WizardSilent and not ReadInstallerConsent(ConsentUserSid, Receipt) then
  begin
    Log('Silent installation stopped: consent to both documents for this package, account and PC is required. Run Setup /RECORDCONSENT interactively.');
    Exit;
  end;
  if WizardSilent and FindLegacyUninstall(LegacyCommand, LegacyLocation) then
  begin
    Log('Silent installation stopped: legacy migration requires interactive Setup.');
    Exit;
  end;
  Result := True;
  if not HasWebView2Runtime then
  begin
    if WizardSilent then
    begin
      Log('Silent installation stopped: WebView2 Runtime is not installed.');
      Result := False;
      Exit;
    end;
    if MsgBox(CustomMessage('WebViewMissing'), mbConfirmation, MB_YESNO) = IDNO then
    begin
      Result := False;
    end;
  end;
end;

procedure RefreshPinnedIconsAfterInstall;
var
  ExitCode: Integer;
begin
  try
    if not ExecAsOriginalUser(ExpandConstant('{app}\{#MyAppExeName}'),
      '--refresh-pinned-taskbar-icons', ExpandConstant('{app}'), SW_HIDE,
      ewWaitUntilTerminated, ExitCode) then
      Log('Pinned icon refresh deferred until Harken Search starts: ' + IntToStr(ExitCode))
    else if ExitCode <> 0 then
      Log('Pinned icon refresh returned: ' + IntToStr(ExitCode));
  except
    Log('Pinned icon refresh deferred until Harken Search starts: ' + GetExceptionMessage);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
  begin
    if not UninstallLegacyArisIfPresent then
      Abort;
  end
  else if CurStep = ssPostInstall then
  begin
    SetupCompleted := True;
    RefreshPinnedIconsAfterInstall;
  end;
end;

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "contextmenu"; Description: "{cm:ContextMenuTask}"; GroupDescription: "{cm:IntegrationOptions}"; Flags: checkedonce

[Files]
Source: "{#SourceDir}\aris_release_notes.json"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\HarkenSearch.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\HarkenSearch.exe.sig"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\HarkenSearchBootstrap.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\HarkenSearchBootstrap.exe.sig"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\harken-runtime-pair.json"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\lucide.ttf"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\splash_beta.png"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\HarkenSearchProToolsBridge.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\HarkenExternalAiMcp.exe"; DestDir: "{app}"; Flags: ignoreversion
; App-local Microsoft VC143 CRT and OpenMP runtime for clean Windows installs.
Source: "{#SourceDir}\*140*.dll"; DestDir: "{app}"; Flags: ignoreversion

; 旧卸载器身份校验依赖 signtool：构建时同时提供 /DSignToolPath=<signtool.exe 路径>
; 与 /DTrustedSignerSubject=<预期证书主体子串> 才会打包校验工具并启用校验；
; 缺少任一 define 时安装器拒绝（而非盲跑）旧卸载程序。

; Required release notices and provenance records.
Source: "{#SourceDir}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\THIRD_PARTY_COMPONENTS.json"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\third-party-sbom.cdx.json"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\ASSET_PROVENANCE.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\BINARY_PROVENANCE.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\PRIVACY.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\EULA.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\PRIVACY_POLICY.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\OPEN_SOURCE_RELEASE_NOTICE.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\EULA.en.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\PRIVACY_POLICY.en.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\legal\OPEN_SOURCE_RELEASE_NOTICE.en.md"; DestDir: "{app}\docs\legal"; Flags: ignoreversion
Source: "{#SourceDir}\docs\HarkenSearch-Manual-zh-CN.pdf"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "..\docs\legal\EULA.md"; DestDir: "{tmp}"; Flags: dontcopy
Source: "..\docs\legal\PRIVACY_POLICY.md"; DestDir: "{tmp}"; Flags: dontcopy
Source: "..\docs\legal\EULA.en.md"; DestDir: "{tmp}"; Flags: dontcopy
Source: "..\docs\legal\PRIVACY_POLICY.en.md"; DestDir: "{tmp}"; Flags: dontcopy
#ifdef SignToolPath
Source: "{#SignToolPath}"; DestDir: "{tmp}"; Flags: dontcopy
#endif
Source: "{#SourceDir}\AI_FEATURE_DISCLOSURE.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\LICENSES\*"; DestDir: "{app}\LICENSES"; Flags: ignoreversion recursesubdirs createallsubdirs

; 功能裁剪配置（打包系统生成，HMAC 签名保护）
Source: "{#SourceDir}\harken_features.json"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\harken_features.sig"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist

; 第三方 DLL（全部用 skipifsourcedoesntexist — packer.py 已按功能裁剪）
Source: "{#SourceDir}\WebView2Loader.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\onnxruntime.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\models\*"; DestDir: "{app}\models"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "{#SourceDir}\rlottie.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\rlottie-image-loader.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#SourceDir}\reaper_harken.dll"; DestDir: "{app}"; Flags: ignoreversion

; 注意：
; - dbghelp.dll 是 Windows 系统库，通过静态链接（#pragma comment(lib, "dbghelp.lib")）
;   不需要单独打包，系统已包含
; - 不要打包 settings.ini 或 .db 文件！
;   这些应该由程序在首次运行时在 AppData 目录自动生成

[InstallDelete]
Type: files; Name: "{app}\ArisBootstrapCore.lib"
Type: files; Name: "{app}\aris_thesaurus.json"
Type: files; Name: "{app}\aura_diagnostics_live.jsonl"
Type: files; Name: "{app}\user_actions.log"

[UninstallDelete]
Type: filesandordirs; Name: "{commonappdata}\HarkenSearchPlugins"
Type: filesandordirs; Name: "{commonappdata}\HarkenSearchPlugins-dev"
Type: files; Name: "{app}\ArisBootstrapCore.lib"
Type: files; Name: "{app}\aris_thesaurus.json"
Type: files; Name: "{app}\aura_diagnostics_live.jsonl"
Type: files; Name: "{app}\user_actions.log"

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Registry]
; 右键菜单：在文件夹上右键时显示 "使用 Aris 扫描此目录"
; 注意：此功能需要管理员权限
Root: HKCR; Subkey: "Directory\shell\ArisScan"; ValueType: string; ValueName: ""; ValueData: "{cm:ScanDirectory}"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKCR; Subkey: "Directory\shell\ArisScan"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#MyAppExeName}"",0"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKCR; Subkey: "Directory\shell\ArisScan\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"" ""%1"""; Flags: uninsdeletekey; Tasks: contextmenu

; 插件包类型由程序启动时登记，卸载时一并删除
Root: HKCU; Subkey: "Software\Classes\.harkenplugin"; Flags: dontcreatekey uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\HarkenSearch.Plugin"; Flags: dontcreatekey uninsdeletekey

; 文件关联（可选）：如果需要关联特定音频文件格式
; Root: HKCR; Subkey: ".wav"; ValueType: string; ValueName: ""; ValueData: "ArisAudioFile"; Flags: uninsdeletevalue
; Root: HKCR; Subkey: "ArisAudioFile"; ValueType: string; ValueName: ""; ValueData: "Aris Audio File"; Flags: uninsdeletekey
; Root: HKCR; Subkey: "ArisAudioFile\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyAppExeName},0"
; Root: HKCR; Subkey: "ArisAudioFile\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"" ""%1"""

[Code]

function HasSetupParam(const ParamName: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
  begin
    if CompareText(ParamStr(I), ParamName) = 0 then
    begin
      Result := True;
      Exit;
    end;
  end;
end;

function ShouldDeleteUserDataOnUninstall(): Boolean;
begin
  if HasSetupParam('/DELETEUSERDATA') then
  begin
    Result := True;
    Exit;
  end;

  if UninstallSilent then
  begin
    Result := False;
    Exit;
  end;

  Result := MsgBox(CustomMessage('DeleteUserData'), mbConfirmation, MB_YESNO) = IDYES;
end;

// 卸载时清理可选的用户数据；注册表由 [Registry] uninsdeletekey 管理。
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    if ShouldDeleteUserDataOnUninstall() then
    begin
      DelTree(ExpandConstant('{userappdata}\ArisAudio'), True, True, True);
    end;
  end;
end;
