# Nocturno Studio

13-12-2026 · Codex (GPT-6, versión exacta no disponible) · Linux Release · base `c31f807`

## Cómo comparar

Cada columna conserva la misma canción de demostración, el mismo orden de acciones y el mismo encuadre. Cada fase toma como referencia la columna anterior. Las imágenes originales están en el repositorio. Paseo muestra copias temporales que se eliminan según la política del workspace.

| Vista | RC.6 | Sistema | Controles | Pantallas | Pulido |
|---|---|---|---|---|---|
| Playlist | [0](antes/playlist.png) | [1](despues/fase-1/playlist.png) | [2](despues/fase-2/playlist.png) | [3](despues/fase-3/playlist.png) | [4](despues/fase-4/playlist.png) |
| Channel rack | [0](antes/rack.png) | [1](despues/fase-1/rack.png) | [2](despues/fase-2/rack.png) | [3](despues/fase-3/rack.png) | [4](despues/fase-4/rack.png) |
| Piano roll | [0](antes/piano.png) | [1](despues/fase-1/piano.png) | [2](despues/fase-2/piano.png) | [3](despues/fase-3/piano.png) | [4](despues/fase-4/piano.png) |
| Mezclador | [0](antes/mezclador.png) | [1](despues/fase-1/mezclador.png) | [2](despues/fase-2/mezclador.png) | [3](despues/fase-3/mezclador.png) | [4](despues/fase-4/mezclador.png) |
| Navegador | [0](antes/navegador.png) | [1](despues/fase-1/navegador.png) | [2](despues/fase-2/navegador.png) | [3](despues/fase-3/navegador.png) | [4](despues/fase-4/navegador.png) |
| Menú | [0](antes/menu.png) | [1](despues/fase-1/menu.png) | [2](despues/fase-2/menu.png) | [3](despues/fase-3/menu.png) | [4](despues/fase-4/menu.png) |
| Ajustes | [0](antes/ajustes.png) | [1](despues/fase-1/ajustes.png) | [2](despues/fase-2/ajustes.png) | [3](despues/fase-3/ajustes.png) | [4](despues/fase-4/ajustes.png) |
| Sesión | [0](antes/sesion.png) | [1](despues/fase-1/sesion.png) | [2](despues/fase-2/sesion.png) | [3](despues/fase-3/sesion.png) | [4](despues/fase-4/sesion.png) |
| Acerca de | [0](antes/acerca.png) | [1](despues/fase-1/acerca.png) | [2](despues/fase-2/acerca.png) | [3](despues/fase-3/acerca.png) | [4](despues/fase-4/acerca.png) |

## Decisiones por fase

0. Inventario de la RC.6. Se usó `--demo-mixer` con directorios nuevos, sin canciones ni ajustes del usuario. Tras cerrar el rack se añadieron tres clips de ejemplo y se abrieron el piano, el navegador y los menús. El diálogo de créditos se abrió desde Ajustes.
1. La paleta conserva su base violeta. Se aclararon los textos secundarios y se agruparon medidas, tipografía y estados en `theme`. La iluminación se dibuja desde arriba. Las sombras se reutilizan por geometría y escala.
2. Una capa de luz independiente del color permite reutilizar las caras de los botones durante el hover. Los medidores reutilizan segmentos y retienen el pico durante 1,5 s. El LCD separa el vidrio de los dígitos. Los dos puntos separan compás, tiempo y paso, conservando la unidad musical previa.
3. Los clips conservan `SongCache`, `fastClipBox`, `drawPreview` y `drawLabel`. El relleno oscuro destaca las notas y las ondas. Una barra indica la velocidad de cada nota. Se trabajaron también el relieve de los pasos, los insertos, la selección del navegador y la barra de transporte.
4. Se añadieron el reflejo del LCD, el halo al tempo dentro de la franja de repintado, ayudas en vistas vacías y un monograma vectorial para los créditos. El halo y el indicador de conexión consultan el ajuste de animaciones.

## Verificación

Se usaron Xvfb a 1920 × 1080 y renderizado por software. Las pruebas completas se ejecutaron con `--selftest`. La prueba de velocidad se ejecutó por separado con `--selftest "--only=2.6 speed"`. Cada fase tiene un binario propio y un directorio temporal independiente. Los tiempos se expresan en milisegundos por fotograma.

| Fase | Código | Desplazamiento | Pistas inferiores | Cabezal | Vista completa | Aprobados / fallos / omitidos |
|---|---|---:|---:|---:|---:|---:|
| 0 · RC.6 | `c31f807` | 16,4 / 18,8 | 17,5 / 17,6 | 1,2 / 0,9 | 54,6 / 55,1 | 209 / 0 / 8 |
| 1 · Sistema | `ccdad64` | 15,8 | 18,0 | 1,3 | 52,5 | 209 / 0 / 8 |
| 2 · Controles | `5f8979e` | 17,5 | 17,2 | 1,5 | 55,0 | 209 / 0 / 8 |
| 3 · Pantallas | `18d37dd` | 14,3 | 15,9 | 1,1 | 36,5 | 209 / 0 / 8 |
| 4 · Pulido | `c3f02f7` | 14,1 / 15,1 | 16,0 / 17,3 | 0,6 / 0,6 | 42,1 / 33,6 | 209 / 0 / 8 |

El resultado final mejora el desplazamiento de 17,6 a 14,6 ms, el cabezal de 1,05 a 0,60 ms y la vista completa de 54,85 a 37,85 ms. En la fase 2 el cabezal dio 1,5 ms frente a los 1,2 ms iniciales, por encima del margen relativo. En otra pasada específica de esa fase dio 1,1 ms. No se puede garantizar el margen relativo en cada ejecución intermedia.

Las cifras de la tabla proceden de una serie independiente por fases con el compilador y las otras suites parados. Se repitieron los extremos en orden inverso. En cada fila se indican las pasadas en orden cronológico. Para la comparación final se toma la media de las dos pasadas de cada extremo. La suite general no se usa como referencia de velocidad porque algunas ejecuciones coincidieron con compilaciones.

## Incidencias y alcance

- El primer autotest de inventario se interrumpió con señal 143. Se repitió completo. También se reanudaron una compilación y una tanda de mediciones tras interrupciones del lanzador. Se conservaron los resultados de las pruebas que llegaron al final.
- Una primera ejecución de la fase 1 agotó el tiempo de la prueba 1.12.2. En la fase 2 sucedió con el envío de audio de 60 s y la reapertura del proyecto. Las repeticiones completas pasaron sobre los mismos binarios sin tocar el arnés. Los ocho casos omitidos dependen de plugins o de funciones opcionales del entorno, incluido el codificador MP3 de Windows.
- Las medidas preliminares fueron sensibles a la carga. Por ejemplo, el desplazamiento de la fase 1 dio 19,2 ms frente a 16,6 ms en la RC.6 y una pasada posterior alcanzó 23,7 ms. La primera vista completa de la fase 3 dio 71,0 ms. Se extendió la caché a nombres truncados y en la fase 4 se reutilizan posiciones hasta una edición. El límite de 20/2/70 ms se evalúa sin compilación concurrente.
- Se revisaron las capturas a 1×, 1,25×, 1,5× y 2× con ajustes temporales de Xvfb. La prueba en español detectó un solapamiento en el título de la playlist. Se corrigió midiendo con la fuente real y se repitió la captura. Tras añadir un clip y retirarlo, la huella de la zona de prueba volvió a coincidir con la inicial.
- `python3 docs/diseno/contrast.py` verifica 29 pares de la paleta. La auditoría de foco y contraste (`2926ec0`) encontró controles fuera de la navegación con Tab (deslizadores del rack, mezclador y navegador, y botones de herramientas del piano roll y la playlist) y textos desactivados con poco contraste. Ahora todos aceptan foco por teclado sin robarlo al hacer clic. Un anillo de foco aguamarina rodea el control activo (captura en `docs/diseno/despues/fase-5/foco-2.png`). Los nombres de clip, las notas, las etiquetas de pista y las iniciales de la pastilla usan `theme::inkOn`, que elige negro o blanco según la luminancia WCAG del color de usuario. Los controles desactivados usan un color sólido en vez de transparencia. Autotest con el binario final: 210 aprobados, 0 fallos, 8 omitidos. Se mantiene el gris preexistente del selector de colores de pista.
- Latencia de sesión (`824c3eb`): medición opcional de ida y vuelta sobre la comprobación periódica existente. El anfitrión muestra el mayor valor entre los participantes con datos válidos y cada participante el de su enlace. Las lecturas caducadas se descartan y los clientes anteriores siguen con el intercambio habitual. No se altera la sincronización.
- Límites: la validación física se hizo en Xvfb con gestor de ventanas, no en un escritorio real. La latencia no se ha medido en una sesión remota real, solo en pruebas locales. Se recomienda revisión independiente de la invalidación de cachés en la playlist antes de integrar.
