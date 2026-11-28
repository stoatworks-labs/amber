#!/usr/bin/env bash
# amber's verification pass. Everything that can be checked without a human
# looking at Resolume.
set -euo pipefail

# `set -o pipefail` plus `grep -q` in a pipeline exits non-zero when grep closes
# the pipe early, so no `| grep -q` below. See the fleet's pipefail note.

cd "$(dirname "$0")/.."

PYTHON=".venv/bin/python"
if [[ ! -x "$PYTHON" ]]; then
    echo "creating .venv (homebrew python is PEP 668 managed)"
    python3 -m venv .venv
    .venv/bin/pip install --quiet pytest
fi

#---------------------------------------------------------------------------
# Every shader, through a real GLSL compiler, before a host has to find out.
#
# A shader that will not compile presents to an operator as "the effect does
# nothing", with the real message buried in the diagnostics log -- so without
# this it is caught at run time, in a host, or not at all.
#
# --target-env=opengl4.5 with -fauto-map-locations: glslc targets SPIR-V, which
# demands an explicit layout( location ) on every uniform and varying. Those are
# Vulkan rules and not GLSL ones, and without the flag every shader "fails" for
# reasons that have nothing to do with the code.
#
# glslc is optional -- `brew install shaderc` -- so a machine without it skips
# rather than fails.
#---------------------------------------------------------------------------
shaders_compile() {
	local dir bad=0 n=0 shader

	if ! command -v glslc >/dev/null 2>&1; then
		printf '   skipped: glslc not installed (brew install shaderc)\n'
		return 0
	fi

	dir="$( mktemp -d )"

	python3 - "$dir" <<'SHADERS_PY'
import re, sys, pathlib
out = pathlib.Path( sys.argv[ 1 ] )

# Where this repo keeps its GLSL.
FILES = [
	"source/Plugin.cpp",
]

named, unnamed = {}, []
for f in FILES:
	text = pathlib.Path( f ).read_text()
	for m in re.finditer( r'(?:(\w+)\s*(?:\[\s*\])?\s*=\s*)?R"\((.*?)\)"', text, re.S ):
		if m.group( 1 ): named[ m.group( 1 ) ] = m.group( 2 )
		else:            unnamed.append( m.group( 2 ) )
	for m in re.finditer( r'(\w+)\s*=\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+);', text ):
		named.setdefault( m.group( 1 ), "".join(
			s.encode().decode( "unicode_escape" )
			for s in re.findall( r'"((?:[^"\\\n]|\\.)*)"', m.group( 2 ) ) ) )

def emit( name, body ):
	# The vertex shader is the one that writes gl_Position; everything else is a
	# fragment shader. glslc takes the stage from the extension.
	ext = ".vert" if re.search( r"\bgl_Position\s*=", body ) else ".frag"
	( out / ( name + ext ) ).write_text( body )

for name, body in named.items():
	if body.lstrip().startswith( "#version" ) and "void main" in body:
		emit( name, body )
SHADERS_PY

	for shader in "$dir"/*.vert "$dir"/*.frag; do
		[ -e "$shader" ] || continue
		n=$(( n + 1 ))
		if ! glslc --target-env=opengl4.5 -fauto-map-locations \
			   "$shader" -o /dev/null 2>"$dir/err"; then
			printf '   %s does not compile\n' "$( basename "$shader" )"
			sed "s|$dir/||; s|^|      |" "$dir/err"
			bad=$(( bad + 1 ))
		fi
	done

	if [ "$n" -eq 0 ]; then
		# No shaders at all is a FAILURE, not a pass. It means the extraction
		# above has lost track of where this repo keeps its GLSL, and a check
		# that silently looks at nothing is worse than no check.
		printf '   no shaders were extracted -- the extraction has gone stale\n'
		rm -rf "$dir"
		return 1
	fi

	if [ "$bad" -eq 0 ]; then
		printf '   %d shaders, all compile\n' "$n"
	fi
	rm -rf "$dir"
	return "$bad"
}

echo
echo "== shaders =="
shaders_compile

echo
echo "== third-party notices =="
# The plugin links Ruffle and a couple of hundred crates, and their notices have
# to ship with it. A Cargo.lock change that is not followed by a regenerated
# THIRD-PARTY-NOTICES.txt fails here rather than going out in a release.
if command -v cargo >/dev/null 2>&1; then
	python3 scripts/third-party-notices.py --check
else
	printf '   skipped: cargo not installed\n'
fi

echo
echo "== capability report =="
./tools/amber doctor || echo "(doctor reported gaps -- tests will skip accordingly)"

echo
echo "== fixtures =="
"$PYTHON" tests/make_fixtures.py

echo
echo "== tests =="
"$PYTHON" -m pytest tests/ -q

echo
echo "== alpha, in a real GL context =="
# Needs the CMake build (build/ambergl). The negative run draws the way 0.1.3
# did and has to fail, or the checks above it prove nothing.
if [[ -x build/ambergl ]]; then
	./build/ambergl --alpha tests/fixtures/half-alpha.swf tests/fixtures/shape.swf
	negative="$( mktemp )"
	if ./build/ambergl --alpha-negative tests/fixtures/half-alpha.swf tests/fixtures/shape.swf >"$negative" 2>&1; then
		cat "$negative"
		rm -f "$negative"
		echo "   the negative run passed: the alpha checks cannot tell 0.1.3 from now"
		exit 1
	fi
	tail -1 "$negative" | sed 's/^/   negative run, as it must: /'
	rm -f "$negative"
else
	printf '   skipped: build/ambergl not built (cmake --build build)\n'
fi

echo
echo "verify.sh: OK"
