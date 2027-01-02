#!/usr/bin/env bash
# Offline gameplay check. All generated game state lives under the temporary root.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
if [[ ! -x "$root/bin/x64/factorio" || ! -d "$root/data/base" || ! -f "$lib" ]]; then
    echo "Expected a Linux 2.1.28 installation and a built allocator library" >&2
    exit 1
fi
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

# Small, overlapping squares. Two radars share a center, one is in a
# negative chunk. Force frequent sector events and exercise both reset paths.
mkdir -p "$tmp/scenarios/queue" "$tmp/mods/queue_1.0.0"
cat >"$tmp/config.ini" <<EOF
[path]
read-data=$root/data
write-data=$tmp
EOF
cat >"$tmp/mods/queue_1.0.0/info.json" <<'EOF'
{"name":"queue","title":"Radar queue test","author":"Test","version":"1.0.0","factorio_version":"2.1","dependencies":["base"]}
EOF
cat >"$tmp/mods/queue_1.0.0/data-final-fixes.lua" <<'EOF'
local r = data.raw.radar.radar
r.energy_source = {type="void"}
r.energy_per_sector = "5kJ"
r.max_distance_of_sector_revealed = 4
r.max_distance_of_nearby_sector_revealed = 1
EOF
cat >"$tmp/scenarios/queue/control.lua" <<'EOF'
script.on_init(function()
  local s, f = game.surfaces[1], game.forces.player
  s.request_to_generate_chunks({0,0}, 6)
  s.force_generate_chunk_requests()
  f.chart(s, {{-192,-192},{192,192}})
  for _,x in ipairs({-4,4,8}) do
    assert(s.create_entity{name="radar", position={x,5}, force=f})
  end
  storage.count = 0
end)

script.on_event(defines.events.on_sector_scanned, function(e)
  local p = e.chunk_position
  storage.count = storage.count + 1
  log("RQSECTOR " .. e.tick .. " " .. e.radar.unit_number .. " " .. p.x .. " " .. p.y)
end)

script.on_event(defines.events.on_tick, function(e)
  local s, f = game.surfaces[1], game.forces.player
  if e.tick == 120 then f.unchart_chunk({-3,3}, s) end
  if e.tick == 200 then f.clear_chart(s) end
  if e.tick == 210 then f.chart(s, {{-192,-192},{192,192}}) end
  if e.tick == 360 then script.finish_test(storage.count > 30) end
end)
EOF

for mode in 0 2 1; do
    opts=()
    if (( mode )); then
        opts=("LD_PRELOAD=$lib" FA_POOL_GB=-1 FA_STATS=2 "FA_RADAR_QUEUE=$mode")
    fi
    log="$tmp/run$mode.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario queue --map-gen-seed 1234 --test-ticks 400 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        tail -n 15 "$log" >&2
        exit 1
    fi
    sed -n 's/^.*RQSECTOR /RQSECTOR /p' "$log" >"$tmp/events$mode"
    [[ -s "$tmp/events$mode" ]]
    if (( mode )); then
        grep -F '[FA RADAR_QUEUE]' "$log" || { echo "Missing queue diagnostics" >&2; exit 1; }
        grep -Eq "^\[FA RADAR_QUEUE\] mode=$mode on=1 disabled=0 .*hits=[1-9][0-9]* .*mism=0 unexpected=0 " "$log"
        if (( mode == 2 )); then
            grep -Eq '^\[FA RADAR_QUEUE\] .*checks=[1-9]' "$log"
        fi
        cmp "$tmp/events0" "$tmp/events$mode"
    fi
done
echo "PASS radar queue, $(wc -l <"$tmp/events0") events matched unmodified Factorio in shadow and live modes"
