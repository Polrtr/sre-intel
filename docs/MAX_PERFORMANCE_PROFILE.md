# Perfil de optimización máxima

El launcher de SRE-INTEL ofrece un perfil extremo opcional para experimentar con el arranque de LARP-AMD en equipos con recursos limitados.

## Qué cambia

El perfil usa opciones que existen en el catálogo de ajustes de LARP-AMD:

- Salida a 1280x720, FSR en modo Ultra Performance cuando esté disponible y límite de 30 FPS.
- Dos niveles menos de detalle de texturas y antialiasing temporal desactivado.
- Desactiva motion blur y frame generation.
- Pone en bajo sombras, iluminación, reflejos, partículas, agua, volumétricos, tessellation y calidad de texturas.
- Reduce la distancia de hierba/objetos, la calidad de pelo, la resolución de decoraciones y el tamaño de efectos pequeños.
- Configura las opciones de sombras ray-traced como bajas o desactivadas.
- Limita a dos los trabajadores y lecturas concurrentes de DirectStorage y reduce su staging buffer a 16 MiB.
- Omite la secuencia de introducción y los vídeos Bink de una sola reproducción.

El runtime se invoca como Series S para pedir al título el perfil de memoria más pequeño que ofrece LARP-AMD.

## Qué NO hace

No elimina ni edita archivos del juego: no borra archivos RPF, DLL, EXE, texturas, mapas, audio, scripts ni modelos. No cambia el ejecutable ni reconstruye los paquetes. Los recursos permanecen intactos; el perfil solo cambia los ajustes solicitados durante esa ejecución.

Tampoco convierte la CPU en una GPU, añade funciones de hardware ausentes ni garantiza que el título llegue al menú. LARP-AMD puede requerir funciones D3D12 y memoria que el equipo no tenga.

## Ajustes experimentales

LARP-AMD divide su menú F10 en opciones cuyo efecto fue leído en el código del título y una página **Untested**. El perfil escribe varios valores en esa segunda página (por ejemplo, ray tracing, LOD, pelo, sombras y volumétricos), pero el propio proyecto upstream avisa de que su efecto en el host no está comprobado. Son pruebas, no promesas de FPS ni de estabilidad. Las opciones de resolución, límite de FPS, escalado, textura, motion blur y frame generation pertenecen a los ajustes reconocidos por el runtime, pero FSR solo funcionará si LARP-AMD consigue inicializarlo en ese equipo.

## Protección de la configuración

Antes de aplicar el perfil, el CMD hace una copia de settings.ini y lo reemplaza temporalmente. Cuando LARP-AMD termina, restaura el archivo original. Los datos de guardado no se tocan. Los cambios hechos desde F10 durante esa ejecución también son temporales y se descartan al restaurar el archivo original. Si se fuerza el cierre de la ventana, el backup .sre-backup permanece y el siguiente arranque del launcher lo restaura, incluso aunque después se elija el inicio normal.

## Memoria y rendimiento

Este perfil no sustituye al optimizador de RAM de SRE-INTEL: la medición de memoria, el detector de hardware y las estrategias de RAM seguirán siendo desarrollo propio de SRE-INTEL. Reducir el tamaño de la imagen y el detalle gráfico puede bajar la carga gráfica, pero no garantiza reducir la memoria del sistema ni superar los requisitos mínimos del runtime.

## Fuente y compatibilidad

Los nombres y valores proceden del LARP-AMD fijado en el submódulo de este repositorio. Antes de actualizar ese submódulo hay que revisar de nuevo sus opciones y el esquema de settings.ini.
## Automatización y pruebas

El wrapper acepta entradas opcionales para pruebas y automatización:

- `SRE_GAME_INPUT`: ruta completa del EXE o carpeta del título.
- `SRE_LANG_TAG`: idioma de LARP (`en`, `de`, `fr`, `pl`, `tr`, `zh-CN`, `zh-TW` o `auto`).
- `SRE_MAX_OPT`: `S` para aplicar el perfil extremo; cualquier otro valor para el perfil normal.
- `SRE_TITLE_ID`: ID que sustituye al leído desde `MicrosoftGame.config`.

Cuando estas variables no están definidas, el launcher sigue mostrando sus preguntas interactivas.

El test Windows `sre-launcher-smoke` utiliza un LARP simulado y valida cuatro situaciones: aplicación del perfil y restauración exacta del archivo original tras una modificación de prueba; eliminación del `settings.ini` temporal cuando no existía; recuperación de un backup abandonado tras cierre forzado; y restauración aunque el runtime termine con error. No lanza el juego real.