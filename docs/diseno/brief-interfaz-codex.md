# COTOSTUDIO · Rediseño de la interfaz «Nocturno Studio»

Brief para ChatGPT Codex. Léelo entero antes de tocar código.

## 1. Qué queremos

COTOSTUDIO es una DAW colaborativa (C++, JUCE 9 vía Tracktion Engine) con playlist, channel rack, piano roll, mezclador, navegador y sesiones en red. Su tema actual se llama **Nocturno**: violeta muy oscuro, acento lila y lecturas aqua tipo LCD. Funciona, pero se ve «plano y correcto».

Queremos que pase a parecer **un instrumento profesional hecho a mano**: con profundidad, materiales coherentes, detalle fino y personalidad propia. Al abrirlo, un productor debería pensar «esto está trabajado». La referencia de calidad es el nivel de acabado de las mejores DAW y plugins comerciales, **sin copiar a ninguna**: ni su disposición, ni sus iconos, ni sus colores, ni sus nombres.

**Se conserva la identidad de color.** La base sigue siendo violeta-negro con acento lila y aqua para las lecturas. No cambies la paleta por otra; refínala.

## 2. Concepto: «Nocturno Studio»

Una sala de estudio de noche: equipo oscuro y mate, iluminado por los indicadores. La luz sale de los propios controles: el lila es la luz de selección y el aqua la de las pantallas.

Principios, en orden de prioridad:

1. **La música manda.** Clips, notas, ondas y medidores son lo más vivo de la pantalla; el marco se retira.
2. **Una sola fuente de luz.** Viene de arriba: bordes superiores 1 px más claros, sombras suaves abajo. Aplícala igual en todos los componentes.
3. **Tres alturas, no más.** Fondo (ventana) → superficie (paneles) → elevado (controles, menús). Cada altura tiene su color, borde y sombra fijos.
4. **El detalle se gana de cerca.** Hendiduras, marcas de escala, brillo de los LED, punto de ataque de las perillas. Nada de ruido visual de lejos.
5. **Movimiento con intención.** Breve (≤150 ms), local al control y siempre desactivable con el ajuste «Animaciones» que ya existe.

## 3. Sistema de diseño (hazlo primero)

Antes de retocar pantallas, crea los tokens en `Source/Theme.h` / `Source/Theme.cpp` (namespace `theme`) y haz que todo lo demás los use:

- **Color.** Conserva los valores actuales de `theme::colours` como base. Añade:
  - Escalas derivadas: `surface0..3`, `stroke` (sutil / normal / fuerte) y `glow` (lila / aqua / rojo / verde) con alfas definidos.
  - Variantes «pressed», «hover» y «disabled» calculadas, no a ojo.
  - Comprueba el contraste del texto (WCAG AA: 4,5:1 para texto normal y 3:1 para texto grande e iconos).
- **Elevación.** `theme::Elevation { flat, raised, floating }`, con sombra (radio, desplazamiento, alfa) y borde superior de luz. Usa `juce::DropShadow` cacheado en imagen; nunca recalcules sombras en cada `paint`.
- **Radios y trazos.** Una escala (2, 4, 6, 10 px) y grosores de línea (1 px a escala de pantalla, 1,5 px para iconos).
- **Espaciado.** Rejilla de 4 px. Alturas de control: 24, 28 y 32 px.
- **Tipografía.** Siguen Inter (interfaz) y JetBrains Mono (números). Define una escala: `caption 11`, `body 13`, `label 12 semibold`, `title 15 semibold`, `display` para el LCD. Usa cifras tabulares en todas las lecturas numéricas.
- **Iconos.** Se dibujan por código en `theme::drawIcon` sobre una rejilla de 16×16. Revisa todo el juego para que el grosor, los remates y el tamaño óptico sean coherentes. Añade versiones de 20 px donde haga falta.

## 4. Componentes (después del sistema)

Para cada uno: estados normal, hover, pulsado, activo, desactivado y con foco de teclado.

- **Botones y conmutadores.** Superficie mate con borde superior de luz. Al activarse, el lila «se enciende» con un glow interior muy sutil, no un relleno plano.
- **Perillas.** Cuerpo con un leve degradado radial, marca de posición clara y arco de valor en lila. Al arrastrar, el valor aparece en una etiqueta mono. Las de doble sentido (pan) arrancan el arco desde el centro.
- **Faders y medidores.** Ranura hundida, tapa con estrías finas y medidor segmentado verde → ámbar → rojo con retención de pico (1,5 s) y escala en dB legible. Los medidores tienen que ser baratos: precalcula los degradados.
- **Pantalla de transporte (LCD).** La pieza estrella. Vidrio oscuro, dígitos aqua en JetBrains Mono, retroiluminación tenue y separadores de compás:tiempo:tick. Que parezca una pantalla, no una etiqueta.
- **Pasos del channel rack.** Teclas con relieve. Los tiempos fuertes alternan de tono como ahora, pero con más oficio; un paso activo lleva el color del canal y un brillo leve.
- **Clips de playlist y patrones.** Tinta del color del canal con:
  - una cabecera más saturada,
  - el cuerpo más oscuro,
  - la previsualización de notas u onda en el tono claro del mismo color.
  Los seleccionados llevan un contorno lila de 1,5 px. **Respeta las cachés existentes** (`SongCache`, `fastClipBox`, `drawPreview`, `drawLabel`): cambia cómo se generan, no las quites.
- **Piano roll.** Notas con un degradado vertical mínimo, borde más claro arriba y velocidad visible como opacidad o barra fina. El teclado lateral de 88 teclas debe parecer un teclado: teclas negras con caída y Do marcados.
- **Mezclador.** Tiras con cabecera de color del canal, ranuras de efectos como «módulos» encajados y envíos como pequeñas perillas.
- **Menús, callouts, tooltips y diálogos.** Altura «floating», esquinas de 6 px, separadores finos, cabeceras de sección en mayúsculas pequeñas, atajos alineados a la derecha en mono y atenuados.
- **Barras de desplazamiento y asas.** Finas, que se ensanchan al pasar el ratón.
- **Pastilla de sesión.** Avatares de colores de las personas conectadas, estado en vivo con un punto pulsante (respeta «Animaciones») y latencia en mono.

## 5. Toques «firma» (que se note el oficio)

Elige al menos cuatro, bien hechos:

- **Cabezal vivo.** Al reproducir, la línea del cabezal tiene un halo lila muy suave que «respira» con el pulso del tempo (desactivable).
- **Grano Nocturno.** Una textura de ruido casi imperceptible (2–3 % de alfa) en los paneles grandes, generada una vez en imagen y en mosaico. Da materia sin coste.
- **Reflejo de LCD.** Un degradado diagonal muy leve sobre las pantallas aqua.
- **Bordes de luz.** Una línea de 1 px más clara en el borde superior de paneles y controles elevados, coherente en toda la app.
- **Clips que respiran.** El clip que está sonando sube un punto de brillo bajo el cabezal.
- **Estados vacíos con carácter.** Una playlist o un navegador vacío muestran un icono dibujado y una frase útil, no un hueco.
- **Pantalla «Acerca de».** Una composición tipográfica cuidada con el logotipo dibujado por código.

## 6. Restricciones (obligatorias)

- **Rendimiento.**
  - La playlist ya está optimizada (`Source/Playlist.cpp`). Su presupuesto con la canción de prueba grande es: desplazarse ≤ 20 ms por fotograma, franja del cabezal ≤ 2 ms y vista entera ≤ 70 ms (Xvfb, render por software).
  - Ningún cambio visual puede empeorar esas cifras más de un 10 %. Mídelo con el autotest: `COTOSTUDIO --selftest "--only=2.6 speed"`.
  - Las sombras, el grano y los degradados se precalculan en imágenes cacheadas por tamaño y escala.
- **Linux.**
  - Los menús y callouts se dibujan **dentro** de la ventana principal (`menus::embedded()` en `Source/PopupMenuOptions.h`). No crees ventanas de escritorio transparentes: sin compositor se ven con basura alrededor.
  - Pantallas HiDPI con escala no entera: nada de líneas borrosas. Alinea a píxel físico.
- **Sin dependencias nuevas** ni imágenes pesadas. Todo se dibuja por código, como ahora.
- **Arquitectura.** Respeta la estructura: tokens en `theme`, LookAndFeel en `theme::Look` y cada pantalla en su archivo. No cambies comportamiento, atajos ni disposición funcional salvo que se pida.
- **Textos.**
  - Toda cadena visible va con `TRANS (...)` y su traducción en `Resources/Translations/es.txt`.
  - El código y sus comentarios, en inglés, como el resto del repositorio.
- **Ajuste «Animaciones».** Cualquier movimiento nuevo lo respeta (`theme::animationsOn()`).
- **Colaboración.** No toques el modelo, la sincronización (`EditSync`, `Session`) ni el audio.

## 7. Cómo trabajar

1. **Fase 0, inventario.**
   - Captura cada pantalla tal como está: playlist, channel rack, piano roll, mezclador, navegador, menús, ajustes, sesión y diálogos.
   - Arranca la app en Xvfb (`xvfb-run -a -s "-screen 0 1920x1080x24"`) y usa `import -window root`. Usa una canción de ejemplo, nunca datos del usuario.
   - Guarda las capturas en `docs/diseno/antes/`.
2. **Fase 1, sistema.** Tokens, elevación, tipografía, iconos y `theme::Look`. Debe compilar y pasar el autotest completo.
3. **Fase 2, componentes.** Uno por commit: botones, perillas, faders y medidores, LCD, menús…
4. **Fase 3, pantallas.** Playlist, piano roll, channel rack, mezclador, navegador y barra superior.
5. **Fase 4, firma y pulido.** Los toques de la sección 5, los estados vacíos y la pantalla «Acerca de».
6. **Al final de cada fase:**
   - Capturas «después» en `docs/diseno/despues/` (mismos encuadres que «antes»).
   - Autotest completo sin fallos: `COTOSTUDIO --selftest`.
   - Las cifras de `2.6 speed` antes y después.
   - Una nota breve de qué cambió y por qué.

Commits pequeños, con mensajes en inglés que expliquen la intención. No hagas push sin permiso.

## 8. Criterios de aceptación

- [ ] La paleta base sigue siendo la de Nocturno (violeta-negro, lila, aqua), refinada, no sustituida.
- [ ] Todos los componentes usan los tokens; no quedan colores ni radios sueltos en las pantallas.
- [ ] Contraste AA en todo el texto; foco de teclado visible.
- [ ] El rendimiento está dentro del presupuesto de la sección 6, con cifras.
- [ ] Sin ventanas transparentes nuevas en Linux; se ve bien a escala 1×, 1,25×, 1,5× y 2×.
- [ ] Autotest completo sin fallos.
- [ ] Capturas antes y después de cada pantalla.
- [ ] Ningún cambio de comportamiento no pedido.

## 9. Mapa rápido del código

| Qué | Dónde |
| --- | --- |
| Paleta, fuentes, iconos, paneles y movimiento | `Source/Theme.h`, `Source/Theme.cpp` |
| LookAndFeel (botones, combos, menús, texto) | `theme::Look` en `Source/Theme.*`; deslizadores y botones especiales en `Source/Look.h` |
| Barra superior, transporte, LCD, ajustes | `Source/Chrome.cpp`, `Source/MainComponent.cpp` |
| Playlist (con cachés de dibujo) | `Source/Playlist.cpp` |
| Channel rack | `Source/ChannelRack.cpp` |
| Piano roll | `Source/PianoRoll.cpp` |
| Mezclador | `Source/Mixer.cpp` |
| Navegador | `Source/Browser.cpp` |
| Editores de efectos propios | `Source/*Editor.cpp` |
| Menús dentro de la ventana (Linux) | `Source/PopupMenuOptions.h` |
| Traducciones | `Resources/Translations/es.txt` |
| Autotest | `Source/SelfTest.cpp` (`--selftest`, `--only=<texto>`) |
