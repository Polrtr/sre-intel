@echo off
setlocal EnableExtensions DisableDelayedExpansion
chcp 65001 >nul
title SRE-INTEL Launcher

pushd "%~dp0.." >nul
set "SRE_ROOT=%CD%"

set "LARP_DIR=%SRE_ROOT%\third_party\larp-amd"
set "LARP_EXE=%LARP_DIR%\target\release\larp.exe"
if not exist "%LARP_EXE%" set "LARP_EXE=%SRE_ROOT%\bin\larp.exe"

rem Bootstrap automatico de dependencias para Windows 11.
if exist "%LARP_EXE%" goto larp_ready
echo.
echo [SRE-INTEL] Preparando e instalando dependencias automaticamente...

where winget >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Windows no tiene winget/App Installer. Instala "Instalador de aplicacion" desde Microsoft Store.
    pause
    popd
    exit /b 10
)

where git >nul 2>nul
if errorlevel 1 (
    echo [SRE-INTEL] Instalando Git...
    winget install --id Git.Git -e --silent --accept-package-agreements --accept-source-agreements
    if errorlevel 1 (
        echo [ERROR] No se pudo instalar Git.
        pause
        popd
        exit /b 11
    )
)
set "PATH=%PATH%;%ProgramFiles%\Git\cmd;%ProgramFiles%\Git\bin"

where cargo >nul 2>nul
if errorlevel 1 (
    echo [SRE-INTEL] Instalando Rust y Cargo...
    winget install --id Rustlang.Rustup -e --silent --accept-package-agreements --accept-source-agreements
    if errorlevel 1 (
        echo [ERROR] No se pudo instalar Rust.
        pause
        popd
        exit /b 12
    )
)
if exist "%USERPROFILE%\.cargo\bin" set "PATH=%USERPROFILE%\.cargo\bin;%PATH%"
if exist "%USERPROFILE%\.cargo\bin\rustup.exe" "%USERPROFILE%\.cargo\bin\rustup.exe" toolchain install stable-x86_64-pc-windows-msvc
if exist "%USERPROFILE%\.cargo\bin\rustup.exe" "%USERPROFILE%\.cargo\bin\rustup.exe" default stable-x86_64-pc-windows-msvc
if exist "%USERPROFILE%\.cargo\bin" set "PATH=%USERPROFILE%\.cargo\bin;%PATH%"

rem Cargar el entorno MSVC de Visual Studio si CMD no lo tiene activo.
where cl >nul 2>nul
if errorlevel 1 (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "%VSWHERE%" (
        for /f "usebackq tokens=*" %%V in (\`"%VSWHERE%" -latest -products * -property installationPath\`) do set "VSROOT=%%V"
        if defined VSROOT if exist "%VSROOT%\Common7\Tools\VsDevCmd.bat" call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
    )
)
where cl >nul 2>nul
if errorlevel 1 (
    echo [SRE-INTEL] Instalando herramientas C++ de Visual Studio...
    winget install --id Microsoft.VisualStudio.2022.BuildTools -e --silent --accept-package-agreements --accept-source-agreements --override "--wait --quiet --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
    if errorlevel 1 (
        echo [ERROR] No se pudieron instalar las herramientas C++ de Visual Studio.
        echo Abre de nuevo el launcher despues de instalar Visual Studio Build Tools.
        pause
        popd
        exit /b 13
    )
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "%VSWHERE%" (
        for /f "usebackq tokens=*" %%V in (\`"%VSWHERE%" -latest -products * -property installationPath\`) do set "VSROOT=%%V"
        if defined VSROOT if exist "%VSROOT%\Common7\Tools\VsDevCmd.bat" call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64
    )
)
where cargo >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Rust se instalo, pero CMD no encuentra Cargo. Cierra y abre el launcher otra vez.
    pause
    popd
    exit /b 14
)
where cl >nul 2>nul
if errorlevel 1 (
    echo [ERROR] Falta el compilador MSVC de C++. Reinicia Windows y vuelve a abrir el launcher.
    pause
    popd
    exit /b 15
)

if not exist "%LARP_DIR%\Cargo.toml" (
    if exist "%LARP_DIR%" rmdir /s /q "%LARP_DIR%"
    echo [SRE-INTEL] Descargando codigo fuente de LARP-AMD...
    git clone --depth 1 https://github.com/iceboerg00/larp-amd.git "%LARP_DIR%"
    if errorlevel 1 (
        echo [ERROR] No se pudo descargar LARP-AMD.
        pause
        popd
        exit /b 16
    )
    git -C "%LARP_DIR%" fetch --depth 1 origin 6b5c936a56d376f6b3d24225be9cd855eae73b5a
    if errorlevel 1 (
        echo [ERROR] No se pudo descargar la version fijada de LARP-AMD.
        pause
        popd
        exit /b 17
    )
    git -C "%LARP_DIR%" checkout --detach 6b5c936a56d376f6b3d24225be9cd855eae73b5a
    if errorlevel 1 (
        echo [ERROR] No se pudo seleccionar la version fijada de LARP-AMD.
        pause
        popd
        exit /b 18
    )
)
echo.
echo [SRE-INTEL] Compilando LARP-AMD. La primera compilacion puede tardar bastante...
pushd "%LARP_DIR%" >nul
cargo build --release -p larp
if errorlevel 1 (
    popd
    echo [ERROR] La compilacion de LARP-AMD fallo.
    pause
    popd
    exit /b 19
)
popd
if not exist "%LARP_EXE%" (
    echo [ERROR] La compilacion termino, pero no se encontro target\release\larp.exe.
    pause
    popd
    exit /b 20
)
:larp_ready
echo.
echo  ==========================================
echo           SRE-INTEL ^| LAUNCHER
echo  ==========================================
echo.
echo Introduce la ruta completa de game_scarlett_master.exe
echo Tambien puedes pegar la ruta de la carpeta que lo contiene.
echo.
set "GAME_INPUT="
if defined SRE_GAME_INPUT set "GAME_INPUT=%SRE_GAME_INPUT%"
if not defined GAME_INPUT set /p "GAME_INPUT=Ruta (sin comillas): "
if not defined GAME_INPUT goto invalid_game_path

if exist "%GAME_INPUT%\game_scarlett_master.exe" goto input_is_folder
for %%I in ("%GAME_INPUT%") do set "GAME_EXE=%%~fI"
for %%I in ("%GAME_INPUT%") do set "GAME_DIR=%%~dpI"
goto input_parsed

:input_is_folder
set "GAME_EXE=%GAME_INPUT%\game_scarlett_master.exe"
set "GAME_DIR=%GAME_INPUT%\"

:input_parsed

if not exist "%GAME_EXE%" goto invalid_game_path


set "LARP_GAME_DIR=%GAME_DIR%"
set "SRE_EXE=%SRE_ROOT%\build\Release\sre-intel.exe"
if not exist "%SRE_EXE%" set "SRE_EXE=%SRE_ROOT%\build\sre-intel.exe"
if exist "%SRE_EXE%" (
    echo.
    echo [SRE-INTEL] Estado de memoria del sistema:
    "%SRE_EXE%" --memory-report
    echo.
) else (
    echo [SRE-INTEL] El medidor de RAM no esta compilado todavia.
)
set "SRE_HW_EXE=%SRE_ROOT%\build\Release\sre-hardware-check.exe"
if not exist "%SRE_HW_EXE%" set "SRE_HW_EXE=%SRE_ROOT%\build\sre-hardware-check.exe"
if exist "%SRE_HW_EXE%" (
    echo.
    echo [SRE-INTEL] Comprobando D3D12, mesh shaders y memoria...
    "%SRE_HW_EXE%"
) else (
    echo [SRE-INTEL] Diagnostico D3D12 no compilado; se omitira esta comprobacion.
)

set "SRE_DATA_ROOT="
set "SRE_TITLE_DATA="
set "SETTINGS_FILE="
set "BACKUP_FILE="
if defined LARP_DATA_DIR set "SRE_DATA_ROOT=%LARP_DATA_DIR%"
if not defined SRE_DATA_ROOT if defined LOCALAPPDATA set "SRE_DATA_ROOT=%LOCALAPPDATA%\larp\data"


set "LANG_TAG="
if defined SRE_LANG_TAG set "LANG_TAG=%SRE_LANG_TAG%"
if defined LANG_TAG goto language_selected
echo.
echo Idioma del launcher / menu:
echo   1. English
echo   2. Deutsch
echo   3. Francais
echo   4. Polski
echo   5. Turkce
echo   6. Chinese Simplified
echo   7. Chinese Traditional
echo   8. Automatico (idioma de Windows, si esta disponible)
echo.
echo Nota: el catalogo original de LARP-AMD no incluye espanol.
set /p "LANG_CHOICE=Selecciona [8]: "
if "%LANG_CHOICE%"=="1" set "LANG_TAG=en"
if "%LANG_CHOICE%"=="2" set "LANG_TAG=de"
if "%LANG_CHOICE%"=="3" set "LANG_TAG=fr"
if "%LANG_CHOICE%"=="4" set "LANG_TAG=pl"
if "%LANG_CHOICE%"=="5" set "LANG_TAG=tr"
if "%LANG_CHOICE%"=="6" set "LANG_TAG=zh-CN"
if "%LANG_CHOICE%"=="7" set "LANG_TAG=zh-TW"
if "%LANG_CHOICE%"=="8" set "LANG_TAG=auto"
if not defined LANG_TAG set "LANG_TAG=auto"
:language_selected
set "LARP_LANGUAGE=%LANG_TAG%"

set "MAX_CHOICE="
if defined SRE_MAX_OPT set "MAX_CHOICE=%SRE_MAX_OPT%"
if defined MAX_CHOICE goto optimization_choice_selected
echo.
echo ¿Quieres activar OPTIMIZACION MAXIMA?
echo Reduce resolucion, texturas, sombras, reflejos, efectos y distancia de detalle.
echo No borra archivos ni recursos del juego.
echo.
set /p "MAX_CHOICE=S/N: "
:optimization_choice_selected

rem Resolve the title ID after reading all interactive input, so manifest parsing cannot consume it.
set "TITLE_ID=00000000"
if defined SRE_TITLE_ID set "TITLE_ID=%SRE_TITLE_ID%"
if not defined SRE_TITLE_ID if exist "%GAME_DIR%MicrosoftGame.config" call :read_title_id
if defined SRE_DATA_ROOT set "SRE_TITLE_DATA=%SRE_DATA_ROOT%\%TITLE_ID%"
if defined SRE_DATA_ROOT set "SETTINGS_FILE=%SRE_TITLE_DATA%\settings.ini"
if defined SRE_DATA_ROOT set "BACKUP_FILE=%SETTINGS_FILE%.sre-backup"

rem Recover any backup left by a forced close before launching either mode.
if defined BACKUP_FILE call :recover_backup
if errorlevel 1 (
    echo [ERROR] No inicio para proteger la configuracion original.
    pause
    popd
    exit /b 7
)
if /i "%MAX_CHOICE%"=="S" goto max_launch
goto normal_launch

:invalid_game_path
echo.
echo [ERROR] No existe el ejecutable indicado o la ruta esta vacia.
echo Introduce game_scarlett_master.exe o su carpeta, sin comillas.
pause
popd
exit /b 2

:normal_launch
echo.
echo [SRE-INTEL] Inicio normal con perfil Series S.
"%LARP_EXE%" --lang "%LANG_TAG%" run "%GAME_EXE%" --execute --console series-s
set "RUN_RESULT=%ERRORLEVEL%"
goto finish

:max_launch
echo.
echo [SRE-INTEL] Preparando perfil temporal de optimizacion maxima...

rem Override inherited graphics variables so they cannot silently cancel the profile.
set "LARP_NATIVE_OUTPUT="
set "LARP_NATIVE_SIZE="
set "LARP_RESOLUTION=1280x720"
set "LARP_UPSCALER=fsr"
set "LARP_UPSCALER_SCALE=0.333"
set "LARP_FRAME_RATE=30"
set "LARP_TEXTURE_DETAIL=2"
set "LARP_FRAME_GENERATION=0"
set "LARP_SHARPENING=off"
set "LARP_REFLEX=off"
set "LARP_ANTILAG2=0"
set "LARP_DSTORAGE_WORKERS=2"
set "LARP_DSTORAGE_FILE_READS=2"
set "LARP_DSTORAGE_STAGING_MB=16"
set "LARP_SKIP_INTRO=1"
set "LARP_SKIP_BINK=1"

if not defined SRE_DATA_ROOT (
    echo [ERROR] No puedo localizar la carpeta de datos de LARP-AMD.
    pause
    popd
    exit /b 3
)

if not exist "%SRE_TITLE_DATA%" md "%SRE_TITLE_DATA%"
if errorlevel 1 (
    echo [ERROR] No se pudo preparar la carpeta de configuracion.
    pause
    popd
    exit /b 4
)

set "HAD_SETTINGS=0"
if exist "%SETTINGS_FILE%" (
    copy /y "%SETTINGS_FILE%" "%BACKUP_FILE%" >nul
    if errorlevel 1 (
        echo [ERROR] No se pudo respaldar settings.ini. No se aplicaran cambios.
        pause
        popd
        exit /b 5
    )
    set "HAD_SETTINGS=1"
)

copy /y "%SRE_ROOT%\profiles\max-performance.ini" "%SETTINGS_FILE%" >nul
if errorlevel 1 (
    echo [ERROR] No se pudo aplicar el perfil. Intentando restaurar...
    call :restore_settings
    pause
    popd
    exit /b 6
)

echo [SRE-INTEL] Perfil temporal aplicado:
echo   - 1280x720 + FSR Ultra Performance, si el runtime lo admite
echo   - Texturas dos niveles por debajo
echo   - Limite de 30 FPS y frame generation desactivada
echo   - Sombras, reflejos y efectos configurados al minimo
echo   - Menos trabajadores simultaneos de DirectStorage
echo   - Intro y videos de una sola reproduccion omitidos
echo   - Los cambios F10 durante esta sesion no se guardaran
echo.
echo [SRE-INTEL] Iniciando LARP-AMD...
"%LARP_EXE%" --lang "%LANG_TAG%" run "%GAME_EXE%" --execute --console series-s
set "RUN_RESULT=%ERRORLEVEL%"

call :restore_settings
goto finish

:read_title_id
rem MicrosoftGame.config stores TitleId as a dedicated XML element.
for /f "tokens=2 delims=<>" %%A in ('findstr /i /c:"<TitleId>" "%GAME_DIR%MicrosoftGame.config"') do set "TITLE_ID=%%A"
exit /b 0

:recover_backup
if exist "%BACKUP_FILE%" (
    if exist "%SETTINGS_FILE%" del /q "%SETTINGS_FILE%"
    move /y "%BACKUP_FILE%" "%SETTINGS_FILE%" >nul
    if errorlevel 1 (
        echo [ERROR] No se pudo recuperar el settings.ini original.
        echo El backup sigue en: "%BACKUP_FILE%"
        exit /b 1
    )
    echo [SRE-INTEL] Se ha recuperado una configuracion anterior.
)
exit /b 0

:restore_settings
if "%HAD_SETTINGS%"=="1" goto restore_existing_settings
if exist "%SETTINGS_FILE%" del /q "%SETTINGS_FILE%"
if exist "%SETTINGS_FILE%" (
    echo [ERROR] No se pudo quitar el settings.ini temporal.
    exit /b 1
)
echo [SRE-INTEL] Configuracion original restaurada.
exit /b 0

:restore_existing_settings
if not exist "%BACKUP_FILE%" (
    echo [ERROR] Falta el backup de settings.ini; no se puede restaurar.
    exit /b 1
)
copy /y "%BACKUP_FILE%" "%SETTINGS_FILE%" >nul
if errorlevel 1 (
    echo [ERROR] No se pudo restaurar settings.ini.
    echo El backup permanece en: "%BACKUP_FILE%"
    exit /b 1
)
del /q "%BACKUP_FILE%"
if exist "%BACKUP_FILE%" (
    echo [ERROR] settings.ini se restauro, pero no se pudo quitar el backup.
    exit /b 1
)
echo [SRE-INTEL] Configuracion original restaurada.
exit /b 0

:finish
echo.
if not "%RUN_RESULT%"=="0" echo [SRE-INTEL] LARP-AMD termino con codigo %RUN_RESULT%.
echo Puedes revisar los logs de LARP-AMD si no se inicia.
pause
popd
exit /b %RUN_RESULT%