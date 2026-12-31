"""Write what the runtime must know of the game's files (src/runtime/kernel/game.h).

    python tools/game_tables.py <folder with the translation's output> <version>

Reads guest_modules.c and main.c there and writes game_tables.cpp next to them. With the name of a
file as a third argument, that gets the table of the PS4 functions for the test host.
"""
import re
import sys
from pathlib import Path


def numbers(text):
    return [int(n, 16) for n in re.findall(r"0x[0-9a-fA-F]+", text)]


def write(folder, version):
    source, main_c = (folder / "guest_modules.c").read_text(), (folder / "main.c").read_text()
    exports = {name: re.findall(r'\{ "([^"]+)", (0x[0-9a-f]+)ULL \}', body) for name, body in
               re.findall(r"static const RecompModuleExport (\w+)\[\] = \{(.*?)\n\};", source, re.S)}
    starts = {name: numbers(body) for name, body in re.findall(r"static const uint64_t (recomp_module_init_\d+)\[\] = \{(.*?)\n\};", source, re.S)}
    registered = dict(re.findall(r'recomp_module_register\("([^"]+)", (\w+)\);', source))  # the last one counts
    started = dict(re.findall(r'recomp_module_register_init\("([^"]+)", (\w+),', source))
    out = ['// Made by tools/game_tables.py: do not edit.', '#include "kernel/game.h"', "", "namespace kernel {", "namespace {", ""]

    def table(kind, name, rows):
        out.append(f"constexpr {kind} {name}[] = {{" if rows else f"constexpr std::span<const {kind}> {name};")
        if rows:
            out.extend(f"    {row}," for row in rows)
            out.append("};")

    modules = []
    for i, body in enumerate(re.findall(r"RecompModuleUnwindInfo \w+ = \{(.*?)\n    \};", source, re.S)):
        name = re.search(r'\.name = "([^"]+)"', body)[1]
        field = lambda key: re.search(rf"\.{key} = (0x[0-9a-f]+)ULL", body)[1]
        table("GameModule::Export", f"exports_{i}",
              [f'{{"{key.split("#")[0]}", {place}}}' for key, place in exports.get(registered.get(name), [])])
        table("uint64_t", f"starts_{i}", [hex(n) for n in starts.get(started.get(name), []) if n])
        table("GameModule::Segment", f"segments_{i}",
              [f"{{{a}, {b}, {p}}}" for a, b, p in re.findall(r"\{ \.addr = (0x[0-9a-f]+)ULL, \.size = (0x[0-9a-f]+)ULL, \.prot = (\d+) \}", body)])
        modules.append(f'{{"{name}", exports_{i}, starts_{i}, segments_{i}, {field("eh_frame_hdr_addr")}, {field("eh_frame_hdr_size")}, '
                       f'{field("eh_frame_addr")}, {field("eh_frame_size")}}}')
    table("GameModule", "modules", modules)
    table("GameModule::Export", "system_functions", [f'{{"{key}", {place}}}' for key, place in exports["recomp_host_shim_exports"]])
    variables = [numbers(row) for row in re.findall(r"^\s+\{\d+, (0x.*?)\}, //", main_c, re.M)]
    table("GameVariables", "variables", [f"{{{start:#x}, {given:#x}, {size:#x}, {offset:#x}}}" for start, given, size, _, offset in variables])
    parameters = numbers(re.search(r"recomp_init_process_param\(ctx, (\w+)\)", main_c)[1])[0]
    entry = numbers(re.search(r"recomp_setup_entry_args\(ctx, argc, argv, (\w+)\)", main_c)[1])[0]
    out += ["", "} // namespace", "", f'const GameTables game = {{"{version}", {(folder / "guest_image.bin").stat().st_size:#x}, {parameters:#x}, '
            f"{entry:#x}, modules, system_functions, variables}};", "", "} // namespace kernel", ""]
    text = "\n".join(out)
    target = folder / "game_tables.cpp"
    if not target.exists() or target.read_text() != text:
        target.write_text(text)
    print(f"{len(modules)} modules, {len(exports['recomp_host_shim_exports'])} names of PS4 functions, {len(variables)} with thread variables")


if __name__ == "__main__":
    write(Path(sys.argv[1]), sys.argv[2])
