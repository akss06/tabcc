-- Runs on Lua 5.4, which this page has just compiled from C.
local function queens(n)
  local count, cols, d1, d2, first = 0, {}, {}, {}, nil
  local board = {}
  local function place(r)
    if r > n then count = count + 1; first = first or table.concat(board, " "); return end
    for c = 1, n do
      if not (cols[c] or d1[r + c] or d2[r - c + n]) then
        cols[c], d1[r + c], d2[r - c + n], board[r] = true, true, true, c
        place(r + 1)
        cols[c], d1[r + c], d2[r - c + n] = nil, nil, nil
      end
    end
  end
  place(1)
  return count, first
end

for n = 4, 9 do
  local t = os.clock()
  local count, first = queens(n)
  print(("%d queens: %4d solutions, first is %-18s %6.1f ms"):format(n, count, first, (os.clock() - t) * 1000))
end

local words = {}
for w in ("the quick brown fox jumps over the lazy dog and the cat"):gmatch("%a+") do
  words[w] = (words[w] or 0) + 1
end
local keys = {}
for w in pairs(words) do keys[#keys + 1] = w end
table.sort(keys, function(a, b) return words[a] > words[b] or (words[a] == words[b] and a < b) end)
print("most common word: " .. keys[1] .. " (" .. words[keys[1]] .. " times)")
print(pcall(error, { message = "errors unwind too" }))
print(_VERSION)
