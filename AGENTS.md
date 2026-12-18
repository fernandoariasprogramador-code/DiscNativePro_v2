# Reglas de Trabajo y Operación para DiscNativePro (AGENTS.md)

Este documento define la metodología de trabajo estructurada y obligatoria para todos los agentes de Inteligencia Artificial que colaboren en el proyecto **DiscNativePro** (aplicación de DJ nativa para macOS en C++20 y JUCE 8).

---

## 1. Alcance Predeterminado de Proyecto

- **Todas las solicitudes de cambios, mejoras visuales, de audio o arquitectura formuladas por el usuario se asumen SIEMPRE y por defecto para `DiscNativePro`**, a menos que el usuario especifique explícitamente lo contrario.

---

## 2. Protocolo de Trabajo para Requerimientos y Fixes

- **Ejecución directa por defecto:** para correcciones de bugs, ajustes puntuales, mejoras claras o continuaciones de una tarea en curso, ejecutar directamente los cambios sin generar `implementation_plan.md` ni pedir doble confirmación. Solo hacer preguntas breves cuando exista una ambigüedad de comportamiento imposible de resolver leyendo el código.
- **Plan previo opcional (`/plan` o cambios de arquitectura grandes):** únicamente cuando el usuario solicite `/plan` o pida revisar una arquitectura multi-módulo antes de editar, crear `implementation_plan.md` (`request_feedback: true`, `user_facing: true`) y esperar su autorización explícita en el chat.

### Compilación Obligatoria y REGLA DE RELANZAMIENTO

- **Compilación Obligatoria**: Compilar el proyecto (en Windows con `cmake --build build --config Release`) y asegurar 0 errores y 0 warnings en los archivos modificados.
- **REGLA OBLIGATORIA DE RELANZAMIENTO DE LA APP (Auto-Relaunch)**:
  - **Inmediatamente después de compilar con éxito**, volver a levantar el ejecutable actualizado y confirmar que esté corriendo activamente.
- Documentar las modificaciones y comprobaciones en [walkthrough.md](file:///d:/Nacho%20DEV/DJ/walkthrough.md).

---

## 3. Filosofía de Desarrollo: C++20 / JUCE Senior Minimalist

- **YAGNI (You Aren't Gonna Need It)**: No construir abstracciones complejas prematuras.
- **Reutilización Nativa**: Aprovechar las capacidades nativas de JUCE 8 (`juce_audio_devices`, `juce_dsp`, `juce_gui_basics`) y los componentes existentes (`DjButton`, `DjKnob`, `DjLookAndFeel`).
- **Tiempo Real y Concurrencia Segura**: No realizar asignaciones de memoria dinámica (`new`, `malloc`, `std::vector::push_back`) ni bloqueos de hilos dentro del callback de procesamiento de audio en tiempo real (`audioDeviceIOCallback`). Utilizar tipos atómicos (`std::atomic`) y buffers preasignados.

---

## 4. Calidad y Entrega Completa (Full-Output Enforcement)

- **Cero Placeholders**: Queda prohibido emitir código con comentarios evasivos como `// TODO`, `// resto del código`, `/* implement here */` o `...`.
- **Producción Lista**: Todo archivo entregado o editado debe estar completo, rigurosamente estructurado y listo para compilar sin requerir que el usuario intervenga manualmente.

---

## 5. Memoria Compartida entre Agentes (Engram)

- Los agentes que trabajan en este repo comparten memoria persistente mediante **Engram** (servidor MCP `engram`, tools `mem_*`).
- **Store compartido**: `~/.engram/engram.db` (local a la máquina). **Proyecto**: `discnativepro`, fijado con `--project=discnativepro` en la config MCP de cada agente (Qoder, Codex, OpenCode, Antigravity, Command Code).
- **Binding del repo**: `.engram/config.json` (`project_name: DiscNativePro`); está en `.gitignore` porque es estado local.

### Reglas de uso

1. **Al arrancar** una tarea: llamar `mem_current_project` y `mem_context` (o `mem_search`) antes de preguntar al usuario por decisiones ya tomadas en otra sesión.
2. **Guardar proactivamente** con `mem_save` lo que costaría reconstruir: decisiones de arquitectura, fixes (qué estaba mal, por qué y cómo se corrigió), hallazgos de build/CI. No guardar cada evento.
3. **Tras una compactación o reset de contexto**: persistir el resumen con `mem_session_summary` antes de continuar trabajando.
4. **No pedir al usuario que copie/pegue chats**: usar `mem_search` para recuperar el trabajo previo.
5. La memoria es bookkeeping interno: completarla antes de redactar la respuesta final al usuario, y nunca reemplaza la respuesta.

