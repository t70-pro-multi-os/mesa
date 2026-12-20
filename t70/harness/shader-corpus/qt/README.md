# Qt Quick UI shaders for pan-shaderdb

GLSL ES programs in the `.shader_test` format that `pan-shaderdb` (Mesa,
`src/panfrost/tools/bench`) compiles. They follow the shaders that Qt 5
Quick applications draw with: the built-in scene-graph materials of
qtdeclarative 5.15 (`src/quick/scenegraph/shaders/`) and two shaders of Qt
Graphical Effects 5.15 (`src/effects/shaders/`). They keep the structure and
the expressions of the Qt shader with the identifiers renamed, some are
simplified, and each one names the shader it follows in a comment on its
first line.

| file | follows |
|---|---|
| `ui-flat-color.shader_test` | `flatcolor.vert`, `flatcolor.frag` (opacity applied in the shader) |
| `ui-vertex-color.shader_test` | `vertexcolor.vert`, `vertexcolor.frag` |
| `ui-smooth-color.shader_test` | `smoothcolor.vert`, `smoothcolor.frag` (simpler edge offset) |
| `ui-texture-opacity.shader_test` | `opaquetexture.vert`, `texture.frag` |
| `ui-alpha-text.shader_test` | `8bittextmask.frag` (simpler vertex shader) |
| `ui-distance-field-text.shader_test` | `distancefieldtext.vert`, `distancefieldtext.frag` |
| `ui-distance-field-text-outline.shader_test` | `distancefieldtext.vert`, `distancefieldoutlinetext.frag` (one outline threshold) |
| `ui-opacity-mask.shader_test` | Qt Graphical Effects `opacitymask.frag` |
| `ui-brightness.shader_test` | the brightness term of Qt Graphical Effects `brightnesscontrast.frag` |

## License

The scene-graph shaders of qtdeclarative 5.15 carry the Qt license header,
Copyright (C) The Qt Company Ltd.: they may be used under a commercial Qt
license, under the GNU Lesser General Public License version 3, or under
the GNU General Public License version 2 or (at your option) version 3 or
any later version approved by the KDE Free Qt Foundation. The shader files
of Qt Graphical Effects 5.15 have no header of their own; the module is
distributed under the same licenses. The programs here are derived from
those shaders and are under the same terms. They are not under the MIT
license of Mesa, which is why they are kept here and not in the Mesa tree.

## Use

`pan-shaderdb` compiles the files named on its command line, so name these
next to the shaders of the Mesa tree, for example from the root of this
repository:

    pan-shaderdb MESA/src/panfrost/tools/bench/shaders/*.shader_test shader-corpus/qt/*.shader_test > run.tsv
