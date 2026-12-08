# lua: the language, the interpreter's options and arg table, stdin and
# stdout, io and os through the shell (files, tmpfile, tmpname, remove,
# rename, popen, execute, getenv), require, warnings, os.exit and error
# reports. Messages go to stdout so they are compared too.
# needs: lua
# skip-unless: lua -v 2>&1 | grep -q '^Lua 5\.4'
exec 2>&1
echo "== language"
lua -e 'print(_VERSION)'
lua -e 'print(1 + 1, 7 // 2, 7 / 2, 2^10, 10 % 3, math.maxinteger)'
lua -e 'print(string.format("%5.2f|%d|%s|%q", 3.14159, 42, "x", "a\nb"))'
lua -e 'local t = {} for w in ("the quick brown fox"):gmatch("%a+") do t[#t+1] = w:upper() end print(table.concat(t, ","))'
lua -e 'print(("hello world"):gsub("o", "0"))'
lua -e 'print(utf8.len("héllo"), #"héllo", utf8.char(72, 233))'
lua -e 'local co = coroutine.wrap(function(a) local b = coroutine.yield(a + 1) print("got", b) return "done" end) print(co(1)) print(co(10))'
lua -e 'local ok, e = pcall(error, "msg", 0) print(ok, e)'
lua -e 'print(math.type(1), math.type(1.0), math.type("1"), 3 | 5, 6 & 3, 1 << 4, ~0)'
lua -e 'print(tostring(nil), tonumber("0x10"), tonumber("10", 2), tonumber("z", 36))'
lua -e 'local t = setmetatable({}, {__index = function(_, k) return k * 2 end}) print(t[21])'
lua -e 'goto skip; print("not printed") ::skip:: print("after goto")'
lua -e 'local x <const> = 5; do local c <close> = setmetatable({}, {__close = function() print("closed") end}) print("in") end print(x)'
lua -e 'local t = {5, 2, 8, 1} table.sort(t, function(a, b) return a > b end) print(table.unpack(t))'
lua -e 'print(string.pack(">I2", 258):byte(1, -1))'
echo "== arguments and stdin"
cat > args.lua <<'LUA'
print(arg[0], arg[1], arg[2], #arg, ...)
LUA
lua args.lua one two
cat > lines.lua <<'LUA'
for l in io.lines() do io.write("[", l, "]\n") end
LUA
printf 'a\nb\nc\n' | lua lines.lua
printf 'x y\n12 3.5\n' | lua -e 'print(io.read("l")) print(io.read("n", "n"))'
echo 'print("from stdin", ...)' | lua - p1 p2
echo 'print("dash dash")' > dd.lua
lua -- dd.lua
lua -e 'x = 1' -e 'print(x + 1)'
echo 'return {name = "mod"}' > mod.lua
lua -l mod -e 'print(mod.name)'
lua -l m=mod -e 'print(m.name)'
lua -e 'print(require("mod").name, package.loaded.mod ~= nil)'
echo "== io"
lua -e 'local f = assert(io.open("t.txt", "w")) f:write("one\n", 2, "\n", 3.5, "\n") f:close() for l in io.lines("t.txt") do print("line", l) end'
lua -e 'local f = assert(io.open("n.txt", "w")) f:write("10 20.5\n0x1F -3\n") f:close() f = io.open("n.txt") print(f:read("n", "n", "n", "n")) f:close()'
lua -e 'local f = io.open("t.txt", "a") f:write("four\n") f:close() io.write(io.open("t.txt"):read("a"))'
lua -e 'local f = io.open("t.txt") print(f:seek("end")) print(f:seek("set", 4)) print(f:read(3)) f:close()'
lua -e 'print(io.open("missing.txt"))'
lua -e 'io.write("no newline") io.write("\n")'
lua -e 'io.stdout:write("a", 1, "\n")'
lua -e 'local f = io.tmpfile() f:write("temp data") f:seek("set") print(f:read("a")) f:close()'
lua -e 'local n = os.tmpname() local f = io.open(n, "w") f:write("x") f:close() print(io.open(n):read("a")) print(os.remove(n))'
lua -e 'print(os.remove("missing.txt"))'
lua -e 'print(os.rename("t.txt", "t2.txt")) print(io.open("t2.txt"):read("l"))'
mkdir emptydir
lua -e 'print(os.remove("emptydir"))'
lua -e 'print(io.open("t2.txt", "w"):write("w"):close())'
cat t2.txt; echo
echo "== the shell"
lua -e 'print(os.execute("exit 3"))'
lua -e 'print(os.execute("true"))'
lua -e 'print(os.execute())'
lua -e 'io.write("before ") os.execute("echo child") print("after")'
lua -e 'local p = io.popen("echo out; echo err >&2") print(p:read("a")) print(p:close())'
lua -e 'local p = io.popen("cat > p.txt", "w") p:write("piped in\n") print(p:close()) io.write(io.open("p.txt"):read("a"))'
lua -e 'local p = io.popen("tr a-z A-Z", "w") p:write("shout\n") p:close()'
lua -e 'print(io.popen("exit 5"):close())'
X=exported lua -e 'print(os.getenv("X"), os.getenv("UNSET_VAR_FOR_TEST"))'
Y=notexported
lua -e 'print(os.getenv("Y"))'
echo "== warnings, exit and errors"
lua -W -e 'warn("hello warning")'
lua -e 'warn("@on") warn("a", "b")'
lua -e 'warn("silent")'
LUA_INIT='print("init ran")' lua -e 'print("main")'
LUA_INIT='print("init ran")' lua -E -e 'print("no init")'
lua -e 'os.exit(5)'; echo "status $?"
lua -e 'os.exit(false)'; echo "status $?"
lua -e 'os.exit(true)'; echo "status $?"
lua -e 'io.write("buffered") os.exit(0)'; echo " status $?"
lua -e 'setmetatable({}, {__gc = function() print("gc at close") end})'
lua -e 'setmetatable({}, {__gc = function() print("never") end}) os.exit(0)'
lua -e 'setmetatable({}, {__gc = function() print("gc when exit closes") end}) os.exit(0, true)'
lua -e 'error("boom")'; echo "status $?"
lua -e 'error({})'; echo "status $?"
lua -e 'local t = nil; print(t.x)'; echo "status $?"
lua -e 'print(1 +)'; echo "status $?"
printf 'local x =\n' > bad.lua
lua bad.lua; echo "status $?"
lua missing.lua; echo "status $?"
lua -x; echo "status $?"
lua -e; echo "status $?"
