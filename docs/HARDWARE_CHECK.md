# Diagnostico de hardware de Windows

SRE-INTEL compila \`sre-hardware-check.exe\` en Windows. El launcher lo ejecuta antes de iniciar LARP-AMD, cuando el binario está presente.

## Qué consulta

- RAM física instalada y disponible.
- Límite y margen de memoria comprometible de Windows (RAM más archivo de paginación).
- Adaptadores gráficos de hardware enumerados por DXGI.
- Memoria dedicada y memoria compartida que informa cada adaptador. La memoria compartida procede de la RAM del sistema y no equivale a VRAM dedicada.
- Creación de un dispositivo D3D12, feature level máximo consultable y \`D3D12_FEATURE_D3D12_OPTIONS7\` para el nivel de Mesh Shaders.

## Cómo interpretar el resultado

El README del LARP-AMD fijado indica que el runtime necesita Mesh Shaders y que determinadas asignaciones pueden requerir alrededor de 11 GB; también recomienda dejar el archivo de paginación de Windows administrado por el sistema cuando aparezcan errores de memoria. El diagnóstico muestra los valores reportados por Windows y el controlador, sin modificar esos ajustes.

Si Mesh Shaders aparece como **NO**, el adaptador consultado no anuncia esa capacidad mediante D3D12. Si aparece como **no se pudo consultar**, no se debe interpretar como compatibilidad confirmada. En ambos casos el launcher deja continuar para permitir comprobar el comportamiento real, pero no promete que el juego pueda arrancar.

## Ejecutar manualmente

Desde la carpeta del repositorio, después de compilar en Windows:

\`\`\`cmd
build\\Release\\sre-hardware-check.exe
\`\`\`

Con un generador CMake de configuración única, el ejecutable puede estar directamente en \`build\\sre-hardware-check.exe\`.

Este programa es un diagnóstico, no un benchmark. No mide FPS, no cambia el driver, no asigna VRAM, no modifica el pagefile y no convierte el renderizado D3D12 de LARP en renderizado por CPU.
