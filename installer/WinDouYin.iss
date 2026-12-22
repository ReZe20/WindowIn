; WinDouYin 安装器（Inno Setup 6）
; 打包源：win-x64-selfcontained AOT 发布档（目标机零运行时依赖）
; 编译："%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe" installer\WinDouYin.iss
; 简体中文语言文件取自 jrsoftware/issrc（经 jsdelivr 镜像），随脚本同目录。
; 「卸载时删数据」不是安装选项：卸载开始时才弹独立选项框，默认不勾。

#define MyAppName "WinDouYin"
#define MyAppVersion "0.1.0"
#define MyAppPublisher "ReZe20"
#define MyAppExeName "WinDouYin.exe"
#define PublishDir "..\WinDouYin\bin\Package\win-x64-selfcontained"

[Setup]
AppId={{7C4A9E2B-3D18-4F6A-9B21-5E8D0C7A1F34}}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
LicenseFile=..\.public\LICENSE
OutputDir=output
OutputBaseFilename=WinDouYin-{#MyAppVersion}-setup-x64
SetupIconFile=..\WinDouYin\Assets\WinDouYin.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName} {#MyAppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ShowLanguageDialog=yes
ArchitecturesInstallIn64BitMode=x64os
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
CloseApplications=yes
CloseApplicationsFilter={#MyAppExeName}
MinVersion=10.0.17763
VersionInfoVersion=0.1.0.0
VersionInfoCompany={#MyAppPublisher}

[Languages]
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
chinesesimplified.StartupShortcut=开机时自动启动 WinDouYin
english.StartupShortcut=Start WinDouYin at login

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "startupicon"; Description: "{cm:StartupShortcut}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#PublishDir}\*"; Excludes: "guard-materials.json*,im-db.key,ticket-guard.json*,mint-jar.json*,anon.empty.json,webprobe.cookies.json*,feed_seen*,feed_unplayed*,search_history*,comment_votes*,settings.json.*,*.log.prev,webview2-login*,mintjar-profile,profiles,settings.json,settings-presets.json,accounts.json*,session.cookies.json*,mcp-access.json,policy.json,usage.json,usage.*.json*,nav-request.json*,crop-cache*.json*,*.config.json,*.token.txt,preview-cache,*.log,*.db,*.db-*,*.sqlite,*.sqlite-*,WebView2,*.WebView2,video-cache*,comment-disk,danmaku-disk,mcp\enroll"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\.public\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
; LGPL 部件声明随包落盘：FFmpeg 是 LGPL 构建，条款全文与对应源码出处必须能离线读到
Source: "..\WinDouYin.Mpv\native\licenses\LGPL-2.1.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion
Source: "NOTICE.txt"; DestDir: "{app}\licenses"; Flags: ignoreversion

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon
Name: "{userstartup}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: startupicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#MyAppName}}"; Flags: nowait postinstall skipifsilent

[Code]
var
  DataRemovalForm: TSetupForm;
  RemoveDataCheckBox: TNewCheckBox;

{ 卸载开始时才问：安装时不再预先勾选，也不写注册表标志 }
procedure ShowDataRemovalOption;
var
  HintText: TNewStaticText;
  OKButton: TNewButton;
begin
  DataRemovalForm := CreateCustomForm(ScaleX(420), ScaleY(160), False, True);
  try
    DataRemovalForm.Caption := '卸载 WinDouYin';
    DataRemovalForm.Position := poScreenCenter;

    HintText := TNewStaticText.Create(DataRemovalForm);
    HintText.Parent := DataRemovalForm;
    HintText.Left := ScaleX(16);
    HintText.Top := ScaleY(14);
    HintText.Width := DataRemovalForm.ClientWidth - ScaleX(32);
    HintText.AutoSize := False;
    HintText.WordWrap := True;
    HintText.Caption := '是否同时删除登录数据、收藏和缓存？' + #13#13 +
      '默认保留，重新安装后仍可沿用原账号；勾选后不可恢复。';
    HintText.AdjustHeight;

    RemoveDataCheckBox := TNewCheckBox.Create(DataRemovalForm);
    RemoveDataCheckBox.Parent := DataRemovalForm;
    RemoveDataCheckBox.Left := ScaleX(16);
    RemoveDataCheckBox.Top := HintText.Top + HintText.Height + ScaleY(10);
    RemoveDataCheckBox.Width := DataRemovalForm.ClientWidth - ScaleX(32);
    RemoveDataCheckBox.Caption := '同时删除登录数据和缓存（不推荐）';
    RemoveDataCheckBox.Checked := False;

    OKButton := TNewButton.Create(DataRemovalForm);
    OKButton.Parent := DataRemovalForm;
    OKButton.Caption := '继续卸载';
    OKButton.Width := DataRemovalForm.CalculateButtonWidth([OKButton.Caption]);
    OKButton.Left := (DataRemovalForm.ClientWidth - OKButton.Width) div 2;
    OKButton.Top := DataRemovalForm.ClientHeight - ScaleY(23 + 12);
    OKButton.Height := ScaleY(23);
    OKButton.ModalResult := mrOk;
    OKButton.Default := True;

    if DataRemovalForm.ShowModal() = mrOk then
    begin
      if RemoveDataCheckBox.Checked then
        DelTree(ExpandConstant('{userappdata}\WinDouYin'), True, True, False);
    end;
  finally
    DataRemovalForm.Free();
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    ShowDataRemovalOption;
end;
