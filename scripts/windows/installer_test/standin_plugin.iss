; A stand-in for the Revere Cloud plugin's installer, for test_installers.ps1 only.
; It has what RevereSetup.iss looks for, and nothing else: the same AppId, written the
; same way (so its uninstall entry's name ends in "}}_is1"), and a dummy file with the
; plugin's name.
#ifndef StagingDir
  #error "Built by scripts/windows/installer_test/test_installers.ps1."
#endif

[Setup]
AppId={{2CC64416-8464-4EB0-849D-67662A8BB5C0}}
AppName=Revere installer test stand-in
AppVersion=test
DefaultDirName={autopf}\Revere Surveillance
DirExistsWarning=no
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DisableProgramGroupPage=yes
OutputBaseFilename=standin

[Files]
Source: "{#StagingDir}\standin.dll"; DestDir: "{app}\system_plugins"; DestName: "revere_cloud_system_plugin.dll"; Flags: ignoreversion
