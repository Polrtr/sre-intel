# Presupuesto de memoria SRE-INTEL

SRE-INTEL implementa su propio medidor de memoria del sistema. En Windows consulta `GlobalMemoryStatusEx`; en sistemas Unix consulta las páginas físicas y disponibles mediante `sysconf`.

Ejecuta:

```cmd
build\Release\sre-intel.exe --memory-report
```

El informe muestra RAM instalada, memoria física disponible, porcentaje de carga y un presupuesto blando recomendado para las asignaciones que pertenezcan al propio SRE-INTEL.

## Regla de reserva

El cálculo deja libre el mayor valor entre 1 GiB y el 25 % de la RAM instalada. El presupuesto recomendado es `max(0, RAM disponible - reserva de seguridad)`. La reserva impide que SRE-INTEL planifique usar toda la RAM que Windows informa como disponible.

Es una instantánea: otros procesos pueden consumir RAM después de la consulta. Este cálculo todavía no impone límites al proceso, no libera memoria, no termina tareas, no modifica el pagefile y no controla las asignaciones internas de LARP-AMD ni del juego.

## Próximas fases

1. Medir el uso real del proceso SRE-INTEL y del framebuffer / buffers internos.
2. Hacer que los asignadores propios respeten un presupuesto configurable.
3. Añadir telemetría durante la ejecución y avisos cuando la memoria disponible caiga.
4. Diseñar una integración optativa con el launcher solo después de comprobar qué límites expone realmente LARP-AMD.

El optimizador es desarrollo nativo de SRE-INTEL; no copia las rutinas de memoria de LARP-AMD.