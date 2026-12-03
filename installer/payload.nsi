Unicode true
RequestExecutionLevel user
SilentInstall silent
SetCompressor /SOLID lzma
!ifndef BUILD_DIR
!error "BUILD_DIR required"
!endif
!ifndef OUT_FILE
!error "OUT_FILE required"
!endif
Name "Sonect Beta 1.0.60"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\Sonect"
Icon "${BUILD_DIR}\ui\sonect-icon.ico"
UninstallIcon "${BUILD_DIR}\ui\sonect-icon.ico"
Section
  nsExec::ExecToStack /TIMEOUT=5000 'taskkill /F /IM Sonect.exe'
  Pop $0
  Pop $1
  Sleep 200
  ClearErrors
  SetOutPath "$INSTDIR"
  SetOverwrite on
  File /r "${BUILD_DIR}\*"
  IfErrors install_failed
  ; Earlier previews included build artifacts; remove them during upgrades.
  Delete "$INSTDIR\shared.lib"
  Delete "$INSTDIR\shared.pdb"
  Delete "$INSTDIR\sonect.pdb"
  SetOutPath "$INSTDIR\ui"
  File /oname=sonect-icon-v20261018.ico "${BUILD_DIR}\ui\sonect-icon.ico"
  File /oname=sonect-icon-v44.ico "${BUILD_DIR}\ui\sonect-icon.ico"
  ; Existing pinned shortcuts may still name v24 or v44. Replace its bytes too rather
  ; than breaking their icon target; newly created shortcuts use the new path.
  File /oname=sonect-icon-v24.ico "${BUILD_DIR}\ui\sonect-icon.ico"
  Delete "$INSTDIR\ui\sonect-icon.jpg"
  ; Typography migration removes the obsolete VPN font on upgrades too.
  Delete "$INSTDIR\ui\vpn\assets\Montserrat.ttf"
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\Uninstall Sonect.exe"
  WriteRegStr HKCU "Software\Sonect" "InstallDir" "$INSTDIR"
  CreateDirectory "$SMPROGRAMS\Sonect"
  Delete "$SMPROGRAMS\Sonect\Sonect.lnk"
  Delete "$DESKTOP\Sonect.lnk"
  CreateShortcut "$SMPROGRAMS\Sonect\Sonect.lnk" "$INSTDIR\Sonect.exe" "" "$INSTDIR\ui\sonect-icon-v20261018.ico" 0 SW_SHOWNORMAL
  CreateShortcut "$DESKTOP\Sonect.lnk" "$INSTDIR\Sonect.exe" "" "$INSTDIR\ui\sonect-icon-v20261018.ico" 0 SW_SHOWNORMAL
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect" "DisplayName" "Sonect"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect" "DisplayIcon" "$INSTDIR\Sonect.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect" "UninstallString" '$"$INSTDIR\Uninstall Sonect.exe$"'
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect" "Publisher" "Sonect"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect" "DisplayVersion" "1.0.60-beta"
  System::Call 'shell32::SHChangeNotify(i 0x00002000, i 0x0005, w "$INSTDIR\Sonect.exe", p 0)'
  System::Call 'shell32::SHChangeNotify(i 0x00002000, i 0x0005, w "$INSTDIR\ui\sonect-icon-v24.ico", p 0)'
  System::Call 'shell32::SHChangeNotify(i 0x00002000, i 0x0005, w "$INSTDIR\ui\sonect-icon-v20261018.ico", p 0)'
  System::Call 'shell32::SHChangeNotify(i 0x00002000, i 0x0005, w "$INSTDIR\ui\sonect-icon-v44.ico", p 0)'
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, p 0, p 0)'
  IfErrors install_failed
  SetErrorLevel 0
  Goto done
install_failed:
  SetErrorLevel 2
done:
SectionEnd
UninstPage uninstConfirm
UninstPage instfiles
Section "Uninstall"
  DeleteRegValue HKCU "Software\RegisteredApplications" "Sonect"
  DeleteRegKey HKCU "Software\Classes\Sonect.Url"
  Delete "$DESKTOP\Sonect.lnk"
  RMDir /r "$SMPROGRAMS\Sonect"
  DeleteRegKey HKCU "Software\Sonect"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonect"
  RMDir /r "$INSTDIR"
SectionEnd
