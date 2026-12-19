# Auditoria tecnica SRE-INTEL — estado real de carga y ejecucion del juego

Este documento describe lo que el codigo fuente de SRE-INTEL (version actual,
reconstruido sobre la arquitectura de LARP-AMD) hace y NO hace con
`game_scarlett_master.exe` y con `xbs_splash.png`. Toda afirmacion esta
soportada por las rutas y lineas del proyecto.

## 1. ¿Se carga y ejecuta realmente game_scarlett_master.exe?

**NO.** Actualmente solo se leen sus cabeceras PE; **no se ejecuta ninguna
instruccion del juego**.

### Evidencia en el codigo

`include/sre/runtime.hpp` (linea 51):
```cpp
    // Read the title's PE headers (identification only; no title code runs).
    Result load_game(const std::string& game_dir);
```

`src/runtime.cpp` (lineas 108-122):
```cpp
Result Runtime::load_game(const std::string& game_dir) {
    ...
    const std::string exe = game_dir + "/game_scarlett_master.exe";
    const PeHeader pe = read_pe_header(exe);
    if (!pe.valid)
        return Result::fail("load_game: not a valid PE image: " + exe);
    game_info_.exe_path = exe;
    game_info_.machine = machine_name(pe.machine);
    game_info_.entry_point = pe.entry_point;
    game_info_.image_base = pe.image_base;
    game_info_.valid = true;
    return Result::ok_result("game headers read: " + ...);
}
```

`read_pe_header` (definida al inicio de `src/runtime.cpp`) solo lee:
- firma MZ/PE,
- COFF header (maquina, entry point, image base).

No mapea secciones, no resuelve importaciones, no crea memoria virtual para el
titulo, no ejecuta el entry point, no emula syscalls de Xbox, no procesa el
bloque TLS, no maneja relocations. Es una identificacion estatica de cabecera.

### Conclusión de este punto

El juego **no se carga ni se ejecuta**. `load_game` devuelve `valid = true`
cuando el archivo es un PE valido, pero el codigo del titulo nunca corre.
Por lo tanto, **no hay comandos graficos reales del juego** que lleguen al
backend CPU.

## 2. Recorrido completo: carga del ejecutable -> backend CPU

### Ruta actual (sintetica)

```
main()
  -> Runtime::init()           -> CpuDevice + CpuBackend en RAM (sin GPU)
  -> Runtime::load_game()      -> SOLO lee cabeceras PE (no ejecuta titulo)
  -> Runtime::run_single_frame()
       -> CommandTranslator    -> traduce comandos SINTETICOS
            ClearColor{40,44,52}
            ClearDepthStencil{1.0}
            DrawTriangle{...}   (triangulos de prueba, no del juego)
            (opcional) textura desde xbs_splash.png
       -> CpuBackend::execute()  -> rasteriza en software sobre Framebuffer
       -> encode_png_framebuffer() -> escribe sre-intel-frame.png
  -> Runtime::shutdown()       -> libera memoria
```

### ¿Recibe comandos graficos reales del juego?

**NO.** Los comandos que ejecuta el backend son:
1. `ClearColor` con valores fijos `{40,44,52,255}` (líneas 136-145 de runtime.cpp).
2. `ClearDepthStencil{1.0}` (líneas 150-158).
3. Dos `DrawTriangle` formando un quad a pantalla completa con color sólido
   `{200,120,60}` (líneas 228-234), o bien un quad texturado con `xbs_splash.png`
   si el juego está cargado (líneas 200-224).

Ninguno de estos comandos proviene del juego. Son comandos de prueba escritos
a mano en `run_single_frame`. El `CommandTranslator` solo traduce el subconjunto
soportado (`ClearColor`, `DrawTriangle`, `ClearRenderTarget`,
`ClearDepthStencil`) y rechaza explícitamente todo lo demás
(`UnsupportedCommand`, computación, ray tracing, etc.).

### Conclusión de este punto

El recorrido existe, pero la entrada es **entrada sintética**, no captura de
comandos gráficos reales de `game_scarlett_master.exe`. El backend CPU
funciona correctamente con esa entrada sintética, pero no representa
ejecución del juego.

## 3. ¿xbs_splash.png es un fallback y el frame representa ejecución del juego?

**xbs_splash.png sí se usa como textura de fallback**, pero **el frame
generado NO representa una ejecución del juego**.

### Evidencia en el codigo

`src/runtime.cpp` (líneas 168-191):
```cpp
    if (!config_.game_dir.empty()) {
        const std::string splash = config_.game_dir + "/xbs_splash.png";
        if (auto r = decode_png(splash, img); r.ok) {
            texture = backend_->create_texture(...);
            ...
            backend_->upload_texture(...);
            ...
            have_texture = true;
        }
    }
```

Luego (líneas 197-224), si se cargó la textura, se dibuja un quad a pantalla
completa con esa textura. Si no, se dibujan dos triángulos de color sólido
`{200,120,60}` (líneas 228-234).

### ¿Es un fallback?

Sí. Cuando `game_dir` está vacío o `xbs_splash.png` no se puede decodificar,
el programa usa triángulos de color sólido en lugar de la textura del juego.

### ¿Representa el frame una ejecución del juego?

**No.** Renderizar una imagen estática (`xbs_splash.png`, que es el logo de
Xbox Series) sobre un quad a pantalla completa es un test de textura, no una
frame del juego. El juego no está ejecutando, no está generando geometría, no
está emitiendo draw calls, no está renderizando su escena. El frame
contiene píxeles reales (la textura decodificada), pero no píxeles
producidos por el motor del juego.

## Resumen honesto

| Pregunta | Respuesta |
|---|---|
| ¿Se carga y ejecuta game_scarlett_master.exe? | No. Solo se leen cabeceras PE. |
| ¿El backend recibe comandos gráficos reales del juego? | No. Recibe comandos sintéticos (clear/triángulos de prueba). |
| ¿xbs_splash.png es fallback? | Sí, como textura de quad a pantalla completa. |
| ¿El frame representa ejecución real del juego? | No. Es una textura estática renderizada por software, no salida del motor del juego. |

## Primera barrera técnica

**No existe un PE loader ni un emulador de ejecución de título.** `load_game`
sólo lee cabeceras. Para que el juego produzca comandos gráficos reales se
necesitaría, como mínimo:
1. Mapear las secciones del PE en memoria virtual del título.
2. Resolver su tabla de importaciones contra un HLE (High-Level Emulation) de
   APIs de Xbox (kernel, D3D12.X, archivos, etc.).
3. Ejecutar el entry point del título (requiere emulación de CPU x86-64,
   manejo de syscalls, gestión de hilos del título, etc.).

Esta es la primera barrera. Hasta que se implemente al menos el mapeo de
secciones y resolución de imports, el título nunca "vive" en memoria y por lo
tanto nunca emite un `Draw` real.

## Mejora funcional siguiente (esta sesión)

Implementar un **PE loader real** en SRE-INTEL que:
- Lea y valide el PE (`MZ`/`PE`, COFF, Optional Header PE32+).
- Mapee las secciones en un buffer de memoria virtual del título.
- Recorra la Import Directory y resuelva importaciones contra una tabla HLE
  mínima (stubs documentados como tales).
- Exponga el entry point y el estado "cargado en memoria".

`Runtime::load_game` pasará de "headers read" a "PE loaded into memory", y se
añadirá un test que valide el loader contra el `game_scarlett_master.exe`
real cuando esté presente. Esto es el primer paso concreto hacia la ejecución
de comandos gráficos reales; no se afirma que el juego ejecute ni que GTA VI
sea compatible.
