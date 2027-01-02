#!/usr/bin/env bash
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/base" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/diffusion" "$tmp/mods"
cat >"$tmp/config.ini" <<EOF_CONFIG
[path]
read-data=$root/data
write-data=$tmp
EOF_CONFIG
cat >"$tmp/mods/mod-list.json" <<'EOF_MODS'
{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":false},
{"name":"quality","enabled":false},{"name":"recycler","enabled":false},
{"name":"space-age","enabled":false}]}
EOF_MODS
cat >"$tmp/scenarios/diffusion/control.lua" <<'EOF_LUA'
local function seed(s,n)
  for x=-n,n do for y=-n,n do
    s.pollute({32*x+16,32*y+16},100+((17*x+37*y)%137))
  end end
end
script.on_init(function()
  assert(not script.active_mods["space-age"] and not script.active_mods.quality)
  local s = game.surfaces[1]
  game.map_settings.pollution.enabled = true
  s.request_to_generate_chunks({0,0},17)
  s.force_generate_chunk_requests()
  seed(s,16)
end)
script.on_event(defines.events.on_tick,function(e)
  local s = game.surfaces[1]
  if e.tick == 81 then seed(s,5) end
  if e.tick == 146 then
    s.clear_pollution()
    seed(s,3)
  end
  if e.tick % 16 == 0 or e.tick == 145 or e.tick == 147 then
    for x=-18,18 do
      local row={}
      for y=-18,18 do
        row[#row+1]=string.format("%.17g",s.get_pollution({32*x+16,32*y+16}))
      end
      log("PTRACE "..e.tick.." "..x.." "..table.concat(row," "))
    end
  end
  if e.tick == 224 then script.finish_test(true) end
end)
EOF_LUA
for mode in vanilla alone preset disabled; do
    opts=()
    if [[ $mode != vanilla ]]; then
        opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_POLLUTION_PREFETCH=1)
        if [[ $mode == disabled ]]; then
            sed -i 's/pollution.enabled = true/pollution.enabled = false/' \
                "$tmp/scenarios/diffusion/control.lua"
        elif [[ $mode == alone ]]; then
            opts+=(FA_SYM=0)
        else
            opts+=(FA_ALL_OPT=1)
        fi
    fi
    log="$tmp/run-$mode.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario diffusion --map-gen-seed 1234 --test-ticks 240 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        sed -n '/Error/,+7p' "$log" | tail -10 >&2
        exit 1
    fi
    sed -n 's/^.*PTRACE /PTRACE /p' "$log" >"$tmp/grid-$mode"
    # Each snapshot must include all 37 rows and 37 values per row.
    # A missing log line or truncated float must not yield a passing trace.
    awk 'NF != 40 || $3 != (NR-1)%37-18 { bad=1 }
         $2 == 224 { final++ }
         END { exit bad || final != 37 || NR < 16*37 }' "$tmp/grid-$mode"
    if [[ $mode == disabled ]]; then
        # The same pollution sources cannot generate work on this map.
        awk '{for (i=4; i<=NF; i++) if ($i != 0) exit 1}' "$tmp/grid-$mode"
        grep -Fq '[FA POLLUTION_PREFETCH] on=1 visits=0 matched=0 issued=0 ' "$log"
        continue
    fi
    cmp "$tmp/grid-vanilla" "$tmp/grid-$mode"
    if [[ $mode != vanilla ]]; then
        line=$(grep -F '[FA POLLUTION_PREFETCH]' "$log")
        echo "$line"
        [[ $line == *'on=1 '* && $line =~ matched=[1-9] && $line =~ issued=[1-9] ]]
    fi
done
echo "PASS pollution_prefetch, $(wc -l <"$tmp/grid-vanilla") rows matched unmodified Factorio, no visits with pollution disabled"
