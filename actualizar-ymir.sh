#!/usr/bin/env bash
# Trae las novedades del Ymir oficial a tu fork (rama retroachievements) sin perder tus cambios.
#
# Uso (desde cualquier carpeta):
#   ~/ymir-ra/actualizar-ymir.sh            actualiza, y si todo sale bien recompila
#   SIN_COMPILAR=1 ~/ymir-ra/actualizar-ymir.sh   solo trae los cambios, sin recompilar
#
# Si algo sale mal NO se pierde nada: antes de tocar el código se crea una etiqueta de respaldo
# (backup-antes-de-actualizar-...) y el script te dice cómo volver atrás.

set -u

REPO="${REPO:-$HOME/ymir-ra}"
RAMA="${RAMA:-retroachievements}"
OFICIAL_URL="${OFICIAL_URL:-https://github.com/ymir-emu/Ymir.git}"
OFICIAL_RAMA="${OFICIAL_RAMA:-main}"

cd "$REPO" || { echo "No encuentro la carpeta $REPO"; exit 1; }

echo "== 1/6 Comprobando tu repositorio"
if [ "$(git branch --show-current)" != "$RAMA" ]; then
    echo "Estás en la rama «$(git branch --show-current)» y este script trabaja sobre «$RAMA»."
    echo "Cambiá con:  git checkout $RAMA"
    exit 1
fi
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "Tenés cambios sin guardar. Guardalos primero con:"
    echo "    git add -A apps vendor && git commit -m \"descripción de lo que cambiaste\""
    echo
    git status --short --untracked-files=no
    exit 1
fi

echo "== 2/6 Buscando novedades en el Ymir oficial"
if ! git remote get-url upstream >/dev/null 2>&1; then
    git remote add upstream "$OFICIAL_URL"
    echo "(agregado el remoto «upstream» -> $OFICIAL_URL)"
fi
if ! git fetch upstream --tags; then
    echo "No pude conectarme al repositorio oficial. Revisá tu conexión y probá de nuevo."
    exit 1
fi

NUEVOS=$(git rev-list --count "HEAD..upstream/$OFICIAL_RAMA")
if [ "$NUEVOS" -eq 0 ]; then
    echo "Tu fork ya está al día con el Ymir oficial. No hay nada para traer."
    exit 0
fi

echo "El Ymir oficial tiene $NUEVOS cambios nuevos:"
git log --oneline "HEAD..upstream/$OFICIAL_RAMA" | head -20
[ "$NUEVOS" -gt 20 ] && echo "... y $((NUEVOS - 20)) más"
echo
echo "Archivos que tocan (y que vos también cambiaste, si hay):"
COMUNES=$(comm -12 <(git diff --name-only "$(git merge-base HEAD upstream/$OFICIAL_RAMA)" HEAD | sort) \
                   <(git diff --name-only "$(git merge-base HEAD upstream/$OFICIAL_RAMA)" "upstream/$OFICIAL_RAMA" | sort))
if [ -n "$COMUNES" ]; then echo "$COMUNES" | sed 's/^/   ⚠ /'; else echo "   (ninguno: no debería haber choques)"; fi
echo

if [ -t 0 ]; then
    read -r -p "¿Traer estos cambios a tu rama? [s/N] " resp
    case "$resp" in s|S|si|SI|sí|Sí) ;; *) echo "Cancelado. No se cambió nada."; exit 0 ;; esac
fi

echo "== 3/6 Creando respaldo"
RESPALDO="backup-antes-de-actualizar-$(date +%Y%m%d-%H%M%S)"
git tag "$RESPALDO"
echo "Etiqueta de respaldo: $RESPALDO"

echo "== 4/6 Uniendo los cambios"
if ! git merge --no-edit "upstream/$OFICIAL_RAMA"; then
    echo
    echo "⚠ Hay choques: tanto el Ymir oficial como vos cambiaron las mismas líneas."
    echo "Archivos con choque:"
    git diff --name-only --diff-filter=U | sed 's/^/   /'
    cat <<MSG

Qué hacer:
  A) Resolverlos:
       1. Abrí cada archivo de la lista. Vas a ver bloques así:
              <<<<<<< HEAD
              (tu versión)
              =======
              (versión del oficial)
              >>>>>>> upstream/$OFICIAL_RAMA
       2. Dejá el código final que corresponda (normalmente las dos cosas juntas), y borrá las líneas
          <<<<<<<, ======= y >>>>>>>.
       3. Cuando termines:   git add -A apps vendor && git commit --no-edit
          y después compilá:   cd $REPO && cmake --build build --parallel
     Si no sabés cómo resolver alguno, pegame el bloque en el chat y lo resolvemos juntos.

  B) Cancelar todo y dejar el repositorio como estaba:
       git merge --abort
MSG
    exit 2
fi

echo "== 5/6 Actualizando librerías externas (submódulos)"
git submodule update --init --recursive

if [ "${SIN_COMPILAR:-0}" = "1" ]; then
    echo "== 6/6 Omitido (SIN_COMPILAR=1)"
    echo "Listo. Para compilar:  cd $REPO && cmake --build build --parallel"
    exit 0
fi

echo "== 6/6 Recompilando (puede tardar)"
export CC="${CC:-clang}" CXX="${CXX:-clang++}"
cmake -S . -B build || { echo "Falló la configuración de CMake."; exit 3; }
if ! cmake --build build --parallel; then
    echo
    echo "⚠ La compilación falló. Pegame las últimas líneas (desde la que dice FAILED) en el chat."
    echo "Si el error menciona «precompiled header», probá:"
    echo "    find build -name 'cmake_pch*.pch' -delete && cmake --build build --parallel"
    echo "Para volver atrás por completo:  git reset --hard $RESPALDO"
    exit 3
fi

echo
echo "✔ Listo: tu Ymir con RetroAchievements incluye las novedades del oficial."
echo "Si querés subir el resultado a GitHub:  git push origin $RAMA"
echo "(el respaldo $RESPALDO se puede borrar cuando confirmes que todo anda: git tag -d $RESPALDO)"
