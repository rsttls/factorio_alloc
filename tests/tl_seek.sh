#!/usr/bin/env bash
# Offline inserter regression. Keep the scenario, mod and logs local.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
if [[ ! -x "$root/bin/x64/factorio" || ! -d "$root/data/base" || ! -f "$lib" ]]; then
    echo "Expected a Linux 2.1.28 installation and a built allocator" >&2
    exit 1
fi
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/seek" "$tmp/mods/seek_1.0.0"
cat >"$tmp/config.ini" <<EOF
[path]
read-data=$root/data
write-data=$tmp
EOF
cat >"$tmp/mods/seek_1.0.0/info.json" <<'EOF'
{"name":"seek","title":"Belt test","author":"Test","version":"1.0.0","factorio_version":"2.1","dependencies":["base"]}
EOF
cat >"$tmp/mods/seek_1.0.0/data-final-fixes.lua" <<'EOF'
data.raw.inserter["fast-inserter"].energy_source = {type="void"}
EOF
cat >"$tmp/scenarios/seek/control.lua" <<'EOF'
local kinds = {"iron-plate", "copper-plate", "coal"}
local function put(belt, lane, offset, kind)
  belt.get_transport_line(lane).insert_at(offset, {name=kinds[kind], count=1})
end

script.on_init(function()
  local s = game.surfaces[1]
  s.request_to_generate_chunks({0,0}, 1)
  s.force_generate_chunk_requests()
  local function create(name,x,y,d)
    return assert(s.create_entity{name=name, position={x+0.5,y+0.5}, direction=d, force="player"})
  end
  storage.chests, storage.inputs, storage.total = {}, {}, 0
  -- Packed, sparse, burner fuel on opposite lanes, and a half-empty tail.
  for row=1,5 do
    local y = row*5-13
    local belts = {}
    for x=-12,11 do
      belts[x] = create("transport-belt",x,y,defines.direction.east)
    end
    storage.inputs[row] = belts[-12]
    for x=(row == 5 and 0 or -12),11 do
      for lane=1,2 do
        for slot=0,3 do
          if row ~= 2 or (x + slot + lane) % 3 == 0 then
            local kind = (row == 3 or row == 4) and lane == row-2 and 3 or (x+lane+slot)%2+1
            put(belts[x],lane,0.05+slot*0.25,kind)
          end
        end
      end
    end
    for _,x in ipairs({-10,-4,2,8}) do
      local arm = create((row == 3 or row == 4) and "burner-inserter" or "fast-inserter",x,y+1,defines.direction.north)
      if row == 2 then arm.set_filter(1,"copper-plate") end
      table.insert(storage.chests,create("steel-chest",x,y+2,defines.direction.north))
    end
  end
end)

script.on_event(defines.events.on_tick, function(e)
  if e.tick % 8 == 0 then
    for row,belt in ipairs(storage.inputs) do
      for lane=1,2 do put(belt,lane,0.05,(e.tick/8+lane+row)%3+1) end
    end
  end
  for i,c in ipairs(storage.chests) do
    for _,kind in ipairs(kinds) do
      local n = c.remove_item{name=kind,count=50}
      if n > 0 then
        storage.total = storage.total + n
        log("BELTITEM "..e.tick.." "..i.." "..kind.." "..n)
      end
    end
  end
  if e.tick == 480 then script.finish_test(storage.total >= 32) end
end)
EOF

for run in vanilla shadow live preset; do
    opts=()
    if [[ $run != vanilla ]]; then
        opts=("LD_PRELOAD=$lib" FA_POOL_GB=-1)
        case $run in
            shadow) opts+=(FA_STATS=2 FA_TL_SEEK=2 FA_SYM=0) ;;
            live)   opts+=(FA_STATS=2 FA_TL_SEEK=1) ;;
            # Exercise the specialized helpers without the diagnostic counters.
            preset) opts+=(FA_STATS=1 FA_TL_SEEK=1 FA_ALL_OPT=1) ;;
        esac
    fi
    log="$tmp/run-$run.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario seek --map-gen-seed 1234 --test-ticks 520 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        grep -Ei 'error|failed|BELTITEM|seek|stack traceback' "$log" | tail -n 15 >&2
        exit 1
    fi
    events="$tmp/events-$run"
    sed -n 's/^.*BELTITEM /BELTITEM /p' "$log" >"$events"
    [[ -s "$events" ]]
    if [[ $run != vanilla ]]; then
        cmp "$tmp/events-vanilla" "$events"
        if [[ $run == preset ]]; then
            grep -Fq 'tl_seek=1(on=1)' "$log"
            continue
        fi
        stats=$(grep -F '[FA TL_SEEK]' "$log")
        echo "$stats"
        [[ $stats == *' on=1 '* && $stats == *' fallback=0 '* && $stats == *' mism=0' ]]
        for field in pickup burner; do
            grep -Eq " $field=[1-9][0-9]*/[1-9]" <<<"$stats"
        done
        for field in position packed past forward reverse; do
            grep -Eq " $field=[1-9]" <<<"$stats"
        done
        if [[ $run == shadow ]]; then
            grep -Eq 'mode=2 .*checks=[1-9]' <<<"$stats"
        else
            grep -Eq 'mode=1 .*checks=0 ' <<<"$stats"
        fi
    fi
done
echo "PASS belt lookup, $(wc -l <"$tmp/events-vanilla") inventory events matched unmodified Factorio in all configurations"
