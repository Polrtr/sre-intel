# SRE-INTEL

**Proyecto independiente de investigación experimental sobre carga PE, ejecución controlada y compatibilidad de APIs Xbox en Windows.**

🌐 **Web oficial:** https://sre-intel.lovable.app  
💻 **Repositorio:** https://github.com/Polrtr/sre-intel

> **Estado actual: Fase 5 en desarrollo — depuración de la IAT y continuación de la ejecución controlada.**

## Progreso técnico

### Fase 1 — PE loader
- Análisis y preparación del ejecutable PE.
- Identificación de 10 secciones en el análisis reportado.

### Fase 2 — Relocations
- 598.282 relocaciones DIR64 reportadas como procesadas.
- Corregida la aplicación de relocaciones para utilizar el delta entre base real y base preferida.
- TLS validado sin callbacks en el análisis realizado.

### Fase 3 — Ejecución controlada
- Ejecutor x86-64 con stack dedicado, captura de excepciones mediante VEH y watchdog.
- Se ha demostrado que el código de entrada del ejecutable real llega a ejecutarse.
- La ejecución todavía termina en una Access Violation controlada; no equivale a que el juego arranque.

### Fase 4 — Análisis y binding de IAT
- Región de tablas investigada en `.rdata`: `0x6793490–0x67942a0`.
- Entradas identificadas como RVAs de 32 bits hacia estructuras con hint y nombre.
- Binding experimental implementado con resolución por nombre mediante HLE y host.
- Los símbolos desconocidos se dejan intactos: no se escriben direcciones inventadas.
- Redirección de `GetProcAddress` y `LoadLibraryA/W` añadida a la capa HLE.
- Corregido un error de doble relocalización.

### Fase 5 — Imports, HLE y siguiente barrera (EN PROCESO)
- Se detectó que el escáner clasificaba cadenas normales como `#ad`, `OFF`, `low` y `Xbox360` como posibles imports. El recuento anterior de 1.457 pendientes estaba inflado por falsos positivos; se está afinando el filtrado.
- Firmas Xbox contrastadas con LARP-AMD para `XMemAlloc(size, attributes)` y `XGameRuntimeInitialize() → S_OK`.
- Implementados stubs HLE iniciales para `XMemAlloc`, `XMemFree` y `XGameRuntimeInitialize`, siguiendo el comportamiento conocido.
- El informe más reciente indica **9/9 tests superados**, incluidos los tests nuevos de HLE y del filtrado del escáner.
- **Trabajo actual:** desensamblar el código alrededor del caller RVA `0x56a1cce` y examinar el slot/destino `0x6797c40` para identificar por qué la ejecución intenta saltar a esa dirección.

## Últimas estadísticas de IAT (antes de corregir los falsos positivos)

El escaneo anterior informó 2.333 candidatos: 16 resueltos mediante HLE, 860 mediante host y 1.457 pendientes. **Estos 1.457 no deben interpretarse como 1.457 imports reales sin resolver**, porque el grupo `[Other]` incluía cadenas de texto que no eran imports. El recuento fiable queda pendiente de repetir el análisis con el filtro corregido.

## Próximos objetivos

1. Identificar el símbolo real asociado al fallo de IAT en `0x6797c40`.
2. Corregir la causa del salto inválido sin inventar direcciones ni stubs.
3. Repetir el binding y publicar estadísticas filtradas y verificables.
4. Volver a ejecutar el entry point y comprobar si supera la barrera actual.
5. Continuar con las APIs Xbox necesarias para la inicialización del título.
6. Más adelante, conectar comandos gráficos reales de D3D12 Xbox al renderizador CPU.

## Estado real y limitaciones

**GTA VI todavía no es compatible ni jugable con SRE-INTEL.** Se ha demostrado ejecución controlada del código de entrada, pero la ejecución se detiene actualmente en una barrera de IAT/acceso a memoria. Los stubs HLE son implementaciones iniciales y no representan una implementación completa de los servicios Xbox. Los stubs D3D12 existentes son software y no constituyen una implementación completa de D3D12 ni un renderizador funcional del juego.

Los resultados reflejan el último informe de desarrollo compartido y deben volver a verificarse con cada compilación.

SRE-INTEL es un proyecto independiente, no afiliado ni respaldado por Rockstar Games o Take-Two Interactive.
