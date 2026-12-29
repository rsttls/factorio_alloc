#!/usr/bin/env bash
# Offline Space Age regression. Generated platform, mod and logs stay local.
set -euo pipefail
ulimit -c 0
root=$(realpath "${1:?pass the extracted Linux 2.1.28 headless directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
if [[ ! -x "$root/bin/x64/factorio" || ! -d "$root/data/space-age" || ! -f "$lib" ]]; then
    echo "Expected a headless installation with Space Age and a built allocator" >&2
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

for mode in 0 3 1 2; do
    opts=()
    if (( mode )); then
        opts=("LD_PRELOAD=$lib" FA_POOL_GB=-1 FA_STATS=2 "FA_AC_BLEND=$mode")
    fi
    # The selection diagnostic also wraps setAsteroidChunkTarget's entry.
    if (( mode == 3 )); then opts+=(FA_AC_RELAXED=3); fi
    log="$tmp/run$mode.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario blend --map-gen-seed 1234 --test-ticks 900 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        grep -Ei 'error|failed|ACITEM|blend|stack traceback' "$log" | tail -n 15 >&2
        exit 1
    fi
    sed -n 's/^.*ACITEM /ACITEM /p' "$log" >"$tmp/events$mode"
    [[ -s "$tmp/events$mode" ]]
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
        cmp "$tmp/events0" "$tmp/events$mode"
    fi
done
echo "PASS collector blend, $(wc -l <"$tmp/events0") inventory events matched unmodified Factorio in all three modes"
