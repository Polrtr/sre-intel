# Plan de Integración LARP-AMD → SRE-INTEL — Fase 2

## Estado actual (Fase 1 completada)
- `larp-pe` portado: parser PE32+ con secciones, imports, TLS, exports
- `larp-loader` portado: `prepare_pe_image()`, `ImportResolver`, `HleResolver`, `HleRegistry`
- `larp-hle` core portado: stubs kernel (GetModuleHandle*, GetModuleFileName*), xmem virtual memory
- `Runtime::load_game()` usa `prepare_pe_image` + `HleResolver` para preparar PE sin ejecutarlo
- 8 tests pasan, `--cpu-only` no crea GPU física

## Hallazgos del diagnóstico PE real (game_scarlett_master.exe)

| Característica | Valor | Implicación |
|---------------|-------|-------------|
| NumberOfRvaAndSizes | 0 | No hay Data Directory estándar |
| Import Directory | Ausente | Imports resueltos dinámicamente, no vía directorio PE |
| Relocation Directory | Ausente (DataDirectory) | Pero sección `.reloc` existe con 2763 bloques / ~598K entradas DIR64 |
| TLS Directory | Ausente (DataDirectory) | Pero sección `.tls` existe con directorio vacío (todos los campos = 0) |
| DLLs importadas | 57 encontradas en `.rdata` | kernel32, xmem, d3d12_xs, GameInput, amd_fidelityfx, etc. |
| Secciones especiales | `.retplne`, `.voltbl`, `.xbld` | Xbox-specific, no estándar Windows |

## Barreras técnicas para ejecutar el entry point

1. **Sin Import Directory estándar**: No se pueden resolver imports vía DataDirectory[1]. Necesario mecanismo alternativo (buscar DLLs por nombre, luego símbolos).
2. **Sin Relocation Directory estándar**: Las relocaciones DIR64 están en la sección `.reloc` pero no referenciadas desde DataDirectory[5]. Necesario escaneo directo de sección.
3. **TLS vacío**: El directorio TLS está cero, no hay callbacks que ejecutar.
4. **Sin ejecución del entry point**: El PE está mapeado pero no se salta a `entry_rva`.

## Fase 2 — Objetivos

1. **Implementar relocaciones DIR64** con validación de límites, escaneando la sección `.reloc` directamente
2. **Implementar inicialización de TLS** validando formato antes de usar
3. **Investigar mecanismo de resolución de APIs Xbox** — las DLLs están como cadenas, necesitan símbolos asociados
4. **Investigar conexión D3D12XboxCreateDevice → CpuDevice** sin GPU física
5. **Añadir tests** para cada nueva funcionalidad
6. **Mantener todos los tests existentes pasando**

## Restricciones de seguridad
- No saltar al entry point todavía
- No ejecutar código del juego
- No inventar imports ni estructuras
- Conservar todos los tests existentes
