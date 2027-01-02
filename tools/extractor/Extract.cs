using System.Diagnostics;
using System.Runtime.InteropServices;
using CUE4Parse.FileProvider;

// Extracts all weapons and skins at once, and keeps the original files of knives and buddies. Local data only: none of this goes
// to the repository.
// The main process lists and counts; workers convert in parallel and stop with it. Stopping and calling again continues where it
// was.
static class Extract {
    static readonly (string Folder, string Where)[] Originals = [("knives", "/Equippables/Melee/"),
        ("buddies", "/Equippables/Buddies/")];

    public static readonly string[] AllMaps = ["Ascent", "Bonsai", "Triad", "Duality", "Port", "Foxtrot", "Canyon",
        "Pitt", "Jam", "Juliett", "Infinity", "Rook", "Plummet"];

    static readonly System.Text.RegularExpressions.Regex AnimatedLevelRx =
        new(@"_Lv([2-9]|\d{2,})_", System.Text.RegularExpressions.RegexOptions.IgnoreCase | System.Text.RegularExpressions.RegexOptions.Compiled);

    public static bool IsAnimatedLevel(string level) => !string.IsNullOrEmpty(level) && AnimatedLevelRx.IsMatch(level);

    public static bool IsReady(string file, string mark) {
        if (!File.Exists(file) || !Versions.IsCurrent(file)) return false;
        using var f = File.OpenRead(file);
        var m = new byte[4];
        return f.Read(m) == 4 && System.Text.Encoding.ASCII.GetString(m) == mark;
    }

    static IEnumerable<CUE4Parse.FileProvider.Objects.GameFile> Files(DefaultFileProvider p, string where) =>
        p.Files.Values.Where(f => f.Path.Contains(where, StringComparison.OrdinalIgnoreCase));
    static string Destination(string cache, string folder, string where, string path) => Path.Combine(cache, folder,
        path[(path.IndexOf(where, StringComparison.OrdinalIgnoreCase) + where.Length)..]);

    [StructLayout(LayoutKind.Sequential)] struct Memory {
        public uint Size, Load;
        public ulong Total, Free, TotalPage, FreePage, TotalVirtual, FreeVirtual, FreeExtended;
    }
    [DllImport("kernel32.dll")] static extern bool GlobalMemoryStatusEx(ref Memory m);

    // Half of the cores, up to 8: leaves machine to play while extracting. Each worker opens the game's files by itself, so more
    // than 5 also need 2 GB of free memory each.
    static int Workers() {
        var n = Math.Clamp(Environment.ProcessorCount / 2, 1, 8);
        var m = new Memory { Size = (uint)Marshal.SizeOf<Memory>() };
        var fit = GlobalMemoryStatusEx(ref m) ? (int)(m.Free >> 31) : 0;
        return Math.Min(n, Math.Max(fit, 5));
    }

    public static int Everything(DefaultFileProvider p, string cache, string? filter) {
        cache = Path.GetFullPath(cache);
        Directory.CreateDirectory(Path.Combine(cache, "skins"));
        var tasks = new List<string>();
        int total = 0, doneCount = 0, failures = 0;
        foreach (var a in Weapon.All.Select(x => x.Name).Append("Knife")) {
            var list = Path.Combine(cache, a + ".skins");
            new Weapon(p, a).Catalog(list);
            total++;
            if (IsReady(Path.Combine(cache, a + ".weapon"), "TRAm")) doneCount++;
            else tasks.Add($"weapon\t{a}");
            foreach (var l in File.ReadAllLines(list).Select(x => x.Split('\t')).Where(x => x.Length == 3)) {
                total++;
                if (IsReady(Path.Combine(cache, "skins", l[1][(l[1].LastIndexOf('/') + 1)..] + ".weapon"), "TRAt"))
                    doneCount++;
                else tasks.Add($"skin\t{l[0]}\t{l[1]}\t{l[2]}");
            }
        }
        foreach (var (folder, where) in Originals)
            for (var i = 0; i < 16; i++) {
                total++;
                if (File.Exists(Path.Combine(cache, folder, $"part{i}.ok"))) doneCount++;
                else tasks.Add($"originals\t{folder}\t{where}\t{i}");
            }
        if (filter != null) {
            tasks = [.. tasks.Where(t => filter == "existing" ? t.StartsWith("weapon\t") || t.StartsWith("skin\t")
                && File.Exists(Path.Combine(cache, "skins", t.Split('\t')[2] is var q ? q[(q.LastIndexOf('/') + 1)..] + ".weapon"
                : "")) : t.Contains(filter, StringComparison.OrdinalIgnoreCase))];
            total = tasks.Count;
            doneCount = 0;
        }
        // Skins in use first.
        var use = Path.Combine(cache, "loadout.txt");
        if (File.Exists(use)) {
            var at = File.ReadAllLines(use).Select(l => l.Split('\t')).Where(l => l.Length == 2).Select(l => l[1]).ToHashSet();
            tasks = [.. tasks.OrderBy(t => t.StartsWith("weapon\t") ? 0 : t.Split('\t') is { Length: 4 } c
                && at.Contains(c[2]) ? 1 : 2)];
        }
        var file = Path.Combine(cache, "extract_queue.txt");
        File.WriteAllLines(file, tasks);
        return RunQueue(cache, tasks, total, doneCount, Workers());
    }

    public static int Precache(DefaultFileProvider p, string cache, string[] flags) {
        cache = Path.GetFullPath(cache);
        Directory.CreateDirectory(cache);
        Directory.CreateDirectory(Path.Combine(cache, "skins"));
        Directory.CreateDirectory(Path.Combine(cache, "finishers"));

        bool doMaps = true, doSkins = true, doFinishers = true, includeLv1 = false;
        HashSet<string>? weaponFilter = null;
        int workers = Workers();
        for (var i = 0; i < flags.Length; i++) {
            var a = flags[i].ToLowerInvariant();
            if (a == "--no-maps") doMaps = false;
            else if (a == "--no-skins") doSkins = false;
            else if (a == "--no-finishers") doFinishers = false;
            else if (a == "--maps-only") { doMaps = true; doSkins = false; doFinishers = false; }
            else if (a == "--finishers-only") { doMaps = false; doSkins = false; doFinishers = true; }
            else if (a == "--skins-only") { doMaps = false; doSkins = true; doFinishers = false; }
            else if (a == "--all-skins") includeLv1 = true;
            else if (a == "--weapons" && i + 1 < flags.Length)
                weaponFilter = flags[++i].Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
                    .ToHashSet(StringComparer.OrdinalIgnoreCase);
            else if (a == "--workers" && i + 1 < flags.Length && int.TryParse(flags[++i], out var w) && w > 0)
                workers = Math.Clamp(w, 1, 12);
        }

        var tasks = new List<string>();
        int total = 0, doneCount = 0;

        if (doMaps) {
            total++;
            if (IsReady(Path.Combine(cache, "Sky.map"), "TRMb")) doneCount++;
            else tasks.Add("map\tSky");
            foreach (var code in AllMaps) {
                var prefix = $"ShooterGame/Content/Maps/{code}/";
                if (!p.Files.Keys.Any(k => k.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))) continue;
                total++;
                if (IsReady(Path.Combine(cache, code + ".map"), "TRMb")) doneCount++;
                else tasks.Add($"map\t{code}");
            }
        }

        var weapons = Weapon.All.Select(x => x.Name).Append("Knife")
            .Where(w => weaponFilter == null || weaponFilter.Contains(w)).ToList();

        var finIndex = Weapon.ReadFinisherIndex(cache);
        var uniqueFinishers = new Dictionary<string, (string Fxc, int Variant)>(StringComparer.OrdinalIgnoreCase);

        foreach (var wName in weapons) {
            var list = Path.Combine(cache, wName + ".skins");
            if (!File.Exists(list)) new Weapon(p, wName).Catalog(list);
            if (doSkins) {
                total++;
                if (IsReady(Path.Combine(cache, wName + ".weapon"), "TRAm")) doneCount++;
                else tasks.Add($"weapon\t{wName}");
            }
            foreach (var c in File.ReadAllLines(list).Select(x => x.Split('\t')).Where(x => x.Length >= 3)) {
                var chroma = c[1];
                var level = c[2];
                var animated = IsAnimatedLevel(level);
                var chromaKey = Weapon.FinisherSafeKey(chroma);
                bool hasFin = false;

                if (doFinishers && !string.IsNullOrEmpty(chromaKey)) {
                    if (wName == "Knife" || !animated) {
                        if (!finIndex.ContainsKey(chromaKey)) finIndex[chromaKey] = "none";
                    } else {
                        var fxc = Weapon.ResolveFinisherFxc(p, chroma, level);
                        if (fxc != null) {
                            var stem = Weapon.FinisherSafeKey(fxc);
                            finIndex[chromaKey] = stem;
                            hasFin = true;
                            if (!uniqueFinishers.ContainsKey(stem))
                                uniqueFinishers[stem] = (fxc, Weapon.ChromaVariantIndex(chroma));
                        } else {
                            finIndex[chromaKey] = "none";
                        }
                    }
                }

                if (doSkins && (includeLv1 || animated || hasFin)) {
                    total++;
                    var skinOut = Path.Combine(cache, "skins", chroma[(chroma.LastIndexOf('/') + 1)..] + ".weapon");
                    if (IsReady(skinOut, "TRAt")) doneCount++;
                    else tasks.Add($"skin\t{c[0]}\t{chroma}\t{level}");
                }
            }
        }

        if (doFinishers) {
            Weapon.WriteFinisherIndex(cache, finIndex);
            foreach (var (stem, (fxc, variant)) in uniqueFinishers.OrderBy(kv => kv.Key, StringComparer.OrdinalIgnoreCase)) {
                total++;
                if (IsReady(Path.Combine(cache, "finishers", stem + ".fin"), "TRFp")) doneCount++;
                else tasks.Add($"finisher\t{stem}\t{fxc}\t{variant}");
            }
            Log.Step("Precache finishers", $"{uniqueFinishers.Count} unique blueprints mapped across {finIndex.Count} skins");
        }

        // Order: maps -> base weapons -> deduplicated finishers -> loadout skins -> remaining animated skins
        var use = Path.Combine(cache, "loadout.txt");
        var worn = File.Exists(use)
            ? File.ReadAllLines(use).Select(l => l.Split('\t')).Where(l => l.Length == 2).Select(l => l[1]).ToHashSet()
            : [];
        tasks = [.. tasks.OrderBy(t =>
            t.StartsWith("map\t") ? 0 :
            t.StartsWith("weapon\t") ? 1 :
            t.StartsWith("finisher\t") ? 2 :
            t.Split('\t') is { Length: 4 } c && worn.Contains(c[2]) ? 3 : 4)];

        var file = Path.Combine(cache, "extract_queue.txt");
        File.WriteAllLines(file, tasks);
        Log.Step("Precache queued", $"{tasks.Count} remaining ({doneCount}/{total} already cached, {workers} workers)");
        return RunQueue(cache, tasks, total, doneCount, workers);
    }

    static int RunQueue(string cache, List<string> tasks, int total, int doneCount, int n) {
        int failures = 0;
        var clock = Stopwatch.StartNew();
        var start = doneCount;
        var gate = new object();
        Console.WriteLine($"PROGRESS {doneCount} {total} 0 -1");
        var children = new List<Process>();
        for (var i = 0; i < n && tasks.Count > 0; i++) {
            var s = new ProcessStartInfo(Environment.ProcessPath!) { RedirectStandardOutput = true, UseShellExecute = false,
                CreateNoWindow = true };
            if (Path.GetFileNameWithoutExtension(Environment.ProcessPath) == "dotnet")
                s.ArgumentList.Add(typeof(Extract).Assembly.Location);
            foreach (var x in new[] { "worker", cache, i.ToString(), n.ToString(), Environment.ProcessId.ToString() })
                s.ArgumentList.Add(x);
            var f = Process.Start(s)!;
            try { f.PriorityClass = ProcessPriorityClass.BelowNormal; } catch {}
            children.Add(f);
            f.OutputDataReceived += (_, e) => {
                if (e.Data is not {} l || !(l.StartsWith("DONE\t") || l.StartsWith("FAILED\t"))) return;
                lock (gate) {
                    if (l.StartsWith("DONE")) doneCount++;
                    else {
                        failures++;
                        Console.WriteLine(l);
                    }
                    var did = doneCount + failures - start;
                    Console.WriteLine(
                        $"PROGRESS {doneCount} {total} {failures} {(int)(clock.Elapsed.TotalSeconds / did * (total - doneCount - failures))} {l.Split('\t')[1]}");
                }
            };
            f.BeginOutputReadLine();
        }
        foreach (var f in children) {
            f.WaitForExit();
            if (f.ExitCode != 0) {
                failures++;
                Console.WriteLine($"FAILED\tworker\tstopped with code {f.ExitCode}");
            }
        }
        if (failures == 0) Chunks.Clean(cache);
        Console.WriteLine($"PROGRESS {doneCount} {total} {failures} 0");
        return 0;
    }

    static bool HasDiskHeadroom(string cache) {
        try {
            var root = Path.GetPathRoot(Path.GetFullPath(cache));
            if (string.IsNullOrEmpty(root)) return true;
            return new DriveInfo(root).AvailableFreeSpace >= (2500L << 20);  // keep >= 2.5 GB free safety margin
        } catch { return true; }
    }

    public static int Worker(DefaultFileProvider p, string cache, int i, int n, int parent) {
        try {
            var owner = Process.GetProcessById(parent);
            new Thread(() => {
                owner.WaitForExit();
                Environment.Exit(0);
            }) { IsBackground = true }.Start();
        } catch (ArgumentException) { return 0; }
        var outside = Console.Out;
        Console.SetOut(TextWriter.Null);
        var k = 0;
        foreach (var t in File.ReadAllLines(Path.Combine(cache, "extract_queue.txt")).Where(_ => k++ % n == i)) {
            var c = t.Split('\t');
            var name = c[1];
            if (!HasDiskHeadroom(cache)) {
                outside.WriteLine($"FAILED\t{name}\tStopped: low disk space (<2.5 GB free)");
                outside.Flush();
                break;
            }
            for (var turn = 0; ; turn++)
                try // the app may have the file open at the time of the swap: tries again
                    {
                    if (c[0] == "map") {
                        var a = Path.Combine(cache, c[1] + ".map");
                        if (c[1] == "Sky") new Map(p, "Ascent").ConvertSky(a);
                        else new Map(p, c[1]).ConvertAsset(a);
                        Versions.Done(a);
                    } else if (c[0] == "finisher") {
                        var a = Path.Combine(cache, "finishers", c[1] + ".fin");
                        if (!IsReady(a, "TRFp")) {
                            Weapon.ConvertFinisherFxc(p, a, c[2], c.Length > 3 ? int.Parse(c[3]) : 0);
                            Versions.Done(a);
                        }
                    } else if (c[0] == "weapon") {
                        var a = Path.Combine(cache, c[1] + ".weapon");
                        new Weapon(p, c[1]).ConvertAsset(a);
                        Shrink(a);
                        Versions.Done(a);
                    } else if (c[0] == "skin") {
                        var a = Path.Combine(cache, "skins", c[2][(c[2].LastIndexOf('/') + 1)..] + ".weapon");
                        foreach (var q in Weapon.ConvertSkin(p, a, c[2], c[3])) Chunks.Split(q, cache);
                        Versions.Done(a);
                    } else Store(p, cache, c[1], c[2], int.Parse(c[3]));
                    outside.WriteLine("DONE\t" + name);
                    break;
                } catch (Exception e) when (turn < 2 && (e is IOException and not FileNotFoundException
                    || e is UnauthorizedAccessException)) { Thread.Sleep(500); } catch (Exception e) {
                    outside.WriteLine($"FAILED\t{t.Replace('\t', ' ')}\t{e.GetType().Name}: {e.Message.ReplaceLineEndings(" ")}");
                    break;
                }
            outside.Flush();
        }
        return 0;
    }

    // Windows' own compression: the file takes about a third less space and opens the same. If it fails, it stays at normal size.
    public static void Shrink(string file) {
        try {
            using var c = Process.Start(new ProcessStartInfo("compact.exe", ["/c", "/exe:xpress8k", file]) { CreateNoWindow =
                true, UseShellExecute = false, RedirectStandardOutput = true });
            c!.StandardOutput.ReadToEnd();
            c.WaitForExit();
        } catch (Exception) {}
    }

    static void Store(DefaultFileProvider p, string cache, string folder, string where, int part) {
        var j = 0;
        foreach (var f in Files(p, where).OrderBy(f => f.Path, StringComparer.Ordinal).Where(_ => j++ % 16 == part)) {
            var d = Destination(cache, folder, where, f.Path);
            Directory.CreateDirectory(Path.GetDirectoryName(d)!);
            File.WriteAllBytes(d, f.Read());
        }
        File.WriteAllText(Path.Combine(cache, folder, $"part{part}.ok"), "");
    }
}
