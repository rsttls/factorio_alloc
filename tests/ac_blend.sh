#!/usr/bin/env bash
# Offline Space Age regression. Generated platform, mod and logs stay local.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
if [[ ! -x "$root/bin/x64/factorio" || ! -d "$root/data/space-age" || ! -f "$lib" ]]; then
    echo "Expected a Linux 2.1.28 installation with Space Age and a built allocator" >&2
    exit 1
fi
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/blend" "$tmp/mods/blend_1.0.0"
cat >"$tmp/config.ini" <<EOF
[path]
read-data=$root/data
write-data=$tmp
EOF
cat >"$tmp/mods/blend_1.0.0/info.json" <<'EOF'
{"name":"blend","title":"Collector test","author":"Test","version":"1.0.0","factorio_version":"2.1","dependencies":["space-age"]}
EOF
cat >"$tmp/mods/blend_1.0.0/data-final-fixes.lua" <<'EOF'
local c = data.raw["asteroid-collector"]["asteroid-collector"]
c.energy_source = {type="void"}
data.raw.planet.nauvis.asteroid_spawn_definitions = {}
EOF
cat >"$tmp/scenarios/blend/control.lua" <<'EOF'
script.on_init(function()
  local f = game.forces.player
  local p = f.create_space_platform{name="blend", planet="nauvis", starter_pack="space-platform-starter-pack"}
  p.apply_starter_pack()
  local s, tiles = p.surface, {}
  for y=-10,-4 do
    for x=-4,4 do
      tiles[#tiles+1] = {name="space-platform-foundation", position={x,y}}
    end
  end
  s.set_tiles(tiles)
  storage.collector = assert(s.create_entity{name="asteroid-collector", position={0.5,-9.5},
                                              direction=defines.direction.north, force=f})
  storage.platform, storage.total = p, 0
end)

script.on_event(defines.events.on_tick, function(e)
  local c = storage.collector
  if e.tick % 210 == 1 then
    storage.platform.create_asteroid_chunks{
      {name="metallic-asteroid-chunk", position={-3,-17}, movement={0,0.008}},
      {name="oxide-asteroid-chunk", position={4,-20}, movement={-0.01,0.005}},
      {name="carbonic-asteroid-chunk", position={-1,-22}, movement={0.01,0.01}}
    }
  end
  for _,kind in ipairs({"metallic","oxide","carbonic"}) do
    local n = c.remove_item{name=kind.."-asteroid-chunk", count=50}
    if n > 0 then
      storage.total = storage.total + n
      log("ACITEM " .. e.tick .. " " .. kind .. " " .. n)
    end
  end
  if e.tick == 840 then script.finish_test(storage.total >= 6) end
end)
EOF

for variant in vanilla blend3 blend1 blend2 shadow live preset relaxed no_blend no_nurbs; do
    mode=0
    nurbs=0
    opts=("LD_PRELOAD=$lib" FA_POOL_GB=-1 FA_STATS=2)
    case "$variant" in
        vanilla) opts=() ;;
        blend3) mode=3; opts+=(FA_AC_BLEND=3 FA_AC_RELAXED=3) ;; # also wraps the target function entry
        blend1) mode=1; opts+=(FA_AC_BLEND=1) ;;
        blend2) mode=2; opts+=(FA_AC_BLEND=2) ;;
        shadow) nurbs=2; opts+=(FA_AC_NURBS=2 FA_SYM=0) ;;
        live) nurbs=1; opts+=(FA_AC_NURBS=1) ;;
        preset) nurbs=1; mode=2; opts+=(FA_ALL_OPT=1) ;;
        relaxed) nurbs=1; mode=2; opts+=(FA_ALL_OPT=1 FA_RELAXED=1) ;;
        no_blend) nurbs=1; opts+=(FA_ALL_OPT=1 FA_AC_BLEND=0) ;;
        no_nurbs) mode=2; opts+=(FA_ALL_OPT=1 FA_AC_NURBS=0) ;;
    esac
    log="$tmp/run$variant.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario blend --map-gen-seed 1234 --test-ticks 900 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        grep -Ei 'error|failed|ACITEM|blend|stack traceback' "$log" | tail -n 15 >&2
        exit 1
    fi
    sed -n 's/^.*ACITEM /ACITEM /p' "$log" >"$tmp/events$variant"
    [[ -s "$tmp/events$variant" ]]
    if [[ $variant != vanilla ]]; then
        grep -Fq "acb=$mode(on=$((mode != 0))) acn=$nurbs(on=$((nurbs != 0)))" "$log"
    fi
    if (( mode )); then
        grep -F '[FA AC_BLEND]' "$log"
        grep -Eq "^\[FA AC_BLEND\] mode=$mode on=1 .*fallback=0 zero=[1-9].*trimmed=[1-9].* skipped=[1-9].* mism=0$" "$log"
        if (( mode != 1 )); then
            grep -Eq '^\[FA AC_BLEND\] .*partial=[1-9]' "$log"
        fi
        if (( mode == 3 )); then
            grep -Fq 'ac_rel=3(on=1)' "$log"
            grep -Eq '^\[FA AC_BLEND\] .*checks=[1-9]' "$log"
        fi
    fi
    if (( nurbs )); then
        grep -F '[FA AC_NURBS]' "$log"
        grep -Eq "^\[FA AC_NURBS\] mode=$nurbs on=1 curves=[1-9][0-9]* rejected=0 .* mism=0$" "$log"
        if (( nurbs == 2 )); then
            grep -Eq '^\[FA AC_NURBS\] .* live=0 checks=[1-9]' "$log"
        else
            grep -Eq '^\[FA AC_NURBS\] .* live=[1-9][0-9]* checks=0 ' "$log"
        fi
    fi
    if [[ $variant != vanilla ]]; then cmp "$tmp/eventsvanilla" "$tmp/events$variant"; fi
done
echo "PASS collector blend and splines, $(wc -l <"$tmp/eventsvanilla") inventory events matched unmodified Factorio"
