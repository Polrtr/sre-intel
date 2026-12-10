# SRE-INTEL

**Proyecto independiente de investigación experimental sobre carga PE, ejecución controlada y compatibilidad de APIs Xbox en Windows.**

🌐 **Web oficial:** https://sre-intel.lovable.app  
💻 **Repositorio:** https://github.com/Polrtr/sre-intel

> **Estado:** Fase 4 en desarrollo — binding de la IAT del título.

## Progreso actual

- **Fase 1 — PE loader:** análisis y preparación del ejecutable PE.
- **Fase 2 — Relocations:** 598.282 relocaciones DIR64 reportadas como aplicadas correctamente. TLS validado sin callbacks.
- **Fase 3 — Ejecución controlada:** ejecutor x86-64 con stack propio, captura de excepciones mediante VEH y watchdog. Los 9 tests de CTest pasan según el último informe.
- **Hito demostrado:** el código de entrada del ejecutable real llegó a ejecutarse y terminó en una Access Violation controlada.
- **Fase 4 — IAT (en desarrollo):** región de tablas delimitada en `.rdata` (`0x6793490–0x67942a0`). Las entradas son RVAs de 32 bits; se está implementando su resolución y binding.

## Componentes implementados

- Loader PE y aplicación de relocaciones DIR64.
- Registro HLE y búsqueda de símbolos por nombre.
- Ejecutor controlado con stack dedicado, VEH y watchdog.
- Stubs software iniciales para APIs de memoria y D3D12 Xbox.
- Asociación experimental entre el dispositivo D3D12 software y `CpuDevice`.

## Próximos objetivos

1. Completar y validar el binding de la IAT.
2. Resolver imports dinámicos mediante HLE/host.
3. Identificar e implementar las siguientes APIs Xbox necesarias.
4. Avanzar en la inicialización del título.
5. Conectar comandos gráficos reales al renderizador CPU.
6. Medir estabilidad, uso de RAM y rendimiento.

## Estado real

**GTA VI todavía no es compatible ni jugable con SRE-INTEL.** Se ha demostrado ejecución controlada del código de entrada, pero la ejecución se detiene actualmente en una barrera de imports/IAT. Los stubs D3D12 existentes son software y no constituyen una implementación completa de D3D12 ni un renderizador funcional del juego.

Los resultados reflejan el último informe de desarrollo y deben volver a verificarse con cada compilación.

SRE-INTEL es un proyecto independiente, no afiliado ni respaldado por Rockstar Games o Take-Two Interactive.
