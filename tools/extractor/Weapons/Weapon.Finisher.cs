using System.Numerics;
using System.Text;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Exports.Animation;
using CUE4Parse.UE4.Assets.Exports.StaticMesh;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.UObject;

// Extracts full world-space weapon finishers from FXC_Finisher_*_Victim blueprints into data/finishers/<key>.fin:
// Format "TRFp":
//   int hasFinisher (0 or 1); if 1:
//   Map.WriteMaterials; Paints.Write;
//   string fxcName;
//   int hideCorpse; float hideCorpseTime; float victimPlayRate; float skyDim;
//   int hasVictimClip; if 1: int tpBoneCount; WriteClip(victimSeq, tpCoreBodies[2]);
//   int propCount; for each prop:
//     Model (Write / WriteMagazine); Bone local (40 bytes); float delay; int hasClip; if 1: WriteClip(propSeq, [m]);
//   WeaponEffects (0 points, Effects.Write, 0 glows, 0 variants);
//   SaveSounds.
sealed partial class Weapon {
    public static int ChromaVariantIndex(string? chroma) {
        if (string.IsNullOrEmpty(chroma)) return 0;
        var b = Brief(chroma);
        var m = System.Text.RegularExpressions.Regex.Match(b, @"_v(\d+)_", System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        if (!m.Success) m = System.Text.RegularExpressions.Regex.Match(b, @"_v(\d+)$", System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        return m.Success && int.TryParse(m.Groups[1].Value, out var v) ? v : 0;
    }

    static string? FindFinisherFxc(DefaultFileProvider game, string chroma, string level) {
        var variant = ChromaVariantIndex(chroma);
        bool IsFinisherPath(string p) => p.Contains("/Finishers/", StringComparison.OrdinalIgnoreCase)
            && Brief(p).StartsWith("FXC_Finisher_", StringComparison.OrdinalIgnoreCase);

        var candidates = new List<string>();
        void ScanPackage(string pkg) {
            if (string.IsNullOrEmpty(pkg) || !game.TryLoadPackage(pkg, out _)) return;
            var chain = Stats.Inheritance(Stats.Standard(game, pkg));
            foreach (var o in chain) {
                foreach (var prop in o.Properties) {
                    var pname = prop.Name.Text;
                    if (pname.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                        || pname.Contains("DeathReaction", StringComparison.OrdinalIgnoreCase)) {
                        if (Stats.Package(prop.Tag?.GenericValue) is {} hit && IsFinisherPath(hit)) candidates.Add(hit);
                    }
                    if (pname is "EffectContainerOverrides" or "EffectOverrides") {
                        foreach (var (k, v) in Effects.Map(prop.Tag?.GenericValue))
                            if ((k.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                                || (Stats.Package(v) is {} vp && IsFinisherPath(vp)))
                                && Stats.Package(v) is {} to && IsFinisherPath(to))
                                candidates.Add(to);
                    }
                }
                if (o.Owner is IoPackage io) {
                    foreach (var imp in io.ImportedPackages.Value) {
                        if (imp == null) continue;
                        if (IsFinisherPath(imp.Name)) candidates.Add(imp.Name);
                        if (imp.Name.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                            && !IsFinisherPath(imp.Name) && game.TryLoadPackage(imp.Name, out var sub) && sub is IoPackage subIo) {
                            foreach (var imp2 in subIo.ImportedPackages.Value)
                                if (imp2 != null && IsFinisherPath(imp2.Name)) candidates.Add(imp2.Name);
                        }
                    }
                }
            }
        }

        ScanPackage(chroma);
        ScanPackage(level);

        if (candidates.Count > 0) {
            var distinct = candidates.Distinct(StringComparer.OrdinalIgnoreCase).ToList();
            string? Pick(Func<string, bool> pred) => distinct.FirstOrDefault(pred);
            if (variant > 0) {
                var vsuf = $"_V{variant}";
                var exact = Pick(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase)
                    && p.EndsWith(vsuf, StringComparison.OrdinalIgnoreCase))
                    ?? Pick(p => p.EndsWith(vsuf, StringComparison.OrdinalIgnoreCase));
                if (exact != null) return exact;
            }
            return Pick(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase)) ?? distinct[0];
        }

        var parts = chroma.Split('/', StringSplitOptions.RemoveEmptyEntries);
        foreach (var seg in parts.Reverse()) {
            if (seg.Equals("Chromas", StringComparison.OrdinalIgnoreCase) || seg.Contains("_Chroma", StringComparison.OrdinalIgnoreCase)
                || seg.Equals("Standard", StringComparison.OrdinalIgnoreCase) || seg.Equals("Guns", StringComparison.OrdinalIgnoreCase))
                continue;
            var prefix = $"ShooterGame/Content/Equippables/Finishers/{seg}/";
            var matches = game.Files.Keys.Where(k => k.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
                && k.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase)
                && Path.GetFileName(k).StartsWith("FXC_Finisher_", StringComparison.OrdinalIgnoreCase))
                .Select(k => "/Game" + k["ShooterGame/Content".Length..^".uasset".Length]).ToList();
            if (matches.Count == 0) continue;
            if (variant > 0) {
                var vsuf = $"_V{variant}";
                var exact = matches.FirstOrDefault(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase)
                    && p.EndsWith(vsuf, StringComparison.OrdinalIgnoreCase))
                    ?? matches.FirstOrDefault(p => p.EndsWith(vsuf, StringComparison.OrdinalIgnoreCase));
                if (exact != null) return exact;
            }
            return matches.FirstOrDefault(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase)) ?? matches[0];
        }
        return null;
    }

    UAnimSequence? ResolveSequence(string? pkg) {
        if (string.IsNullOrEmpty(pkg) || !game.TryLoadPackage(pkg, out var p)) return null;
        if (p.GetExports().OfType<UAnimSequence>().FirstOrDefault() is {} direct) return direct;
        return Sequence(pkg);
    }

    public static string FinisherSafeKey(string s) {
        var b = Brief(s);
        var sb = new StringBuilder(b.Length);
        foreach (var c in b)
            if (char.IsAsciiLetterOrDigit(c) || c == '_' || c == '-') sb.Append(c);
        return sb.ToString();
    }

    public static string? ResolveFinisherFxc(DefaultFileProvider game, string chroma, string level) =>
        FindFinisherFxc(game, chroma, level);

    public static Dictionary<string, string> ReadFinisherIndex(string dataFolder) {
        var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var path = Path.Combine(dataFolder, "finishers", "index.txt");
        if (!File.Exists(path)) return map;
        foreach (var line in File.ReadAllLines(path)) {
            var tab = line.IndexOf('\t');
            if (tab <= 0) continue;
            map[line[..tab]] = line[(tab + 1)..];
        }
        return map;
    }

    public static void WriteFinisherIndex(string dataFolder, Dictionary<string, string> map) {
        var dir = Path.Combine(dataFolder, "finishers");
        Directory.CreateDirectory(dir);
        var path = Path.Combine(dir, "index.txt");
        var tmp = $"{path}.{Environment.ProcessId}.tmp";
        var lines = map.OrderBy(kv => kv.Key, StringComparer.OrdinalIgnoreCase).Select(kv => $"{kv.Key}\t{kv.Value}");
        File.WriteAllLines(tmp, lines);
        for (var i = 0; i < 5; i++) {
            try { File.Move(tmp, path, true); return; } catch (IOException) { Thread.Sleep(50); }
        }
        File.Move(tmp, path, true);
    }

    public static void UpsertFinisherIndex(string dataFolder, string chromaKey, string stem) {
        var map = ReadFinisherIndex(dataFolder);
        map[chromaKey] = stem;
        WriteFinisherIndex(dataFolder, map);
    }

    public static int BuildFinisherIndex(DefaultFileProvider game, string dataFolder) {
        var map = ReadFinisherIndex(dataFolder);
        var unique = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var wName in All.Select(x => x.Name).Append("Knife")) {
            var list = Path.Combine(dataFolder, wName + ".skins");
            if (!File.Exists(list)) new Weapon(game, wName).Catalog(list);
            foreach (var c in File.ReadAllLines(list).Select(x => x.Split('\t')).Where(x => x.Length >= 3)) {
                var key = FinisherSafeKey(c[1]);
                if (string.IsNullOrEmpty(key)) continue;
                if (wName == "Knife" || !Extract.IsAnimatedLevel(c[2])) {
                    map[key] = "none";
                    continue;
                }
                var fxc = FindFinisherFxc(game, c[1], c[2]);
                if (fxc != null) {
                    var stem = FinisherSafeKey(fxc);
                    map[key] = stem;
                    unique.Add(stem);
                } else {
                    map[key] = "none";
                }
            }
        }
        WriteFinisherIndex(dataFolder, map);
        Log.Step("Finisher index", $"{map.Count} skins mapped to {unique.Count} unique finisher blueprints");
        return 0;
    }

    public static int ConvertFinisherMapped(DefaultFileProvider game, string dataFolder, string chroma, string level) {
        var chromaKey = FinisherSafeKey(chroma);
        if (string.IsNullOrEmpty(chromaKey)) return 0;
        var fxc = FindFinisherFxc(game, chroma, level);
        if (fxc == null) {
            UpsertFinisherIndex(dataFolder, chromaKey, "none");
            Log.Step("Finisher", $"none for {Brief(chroma)}");
            return 0;
        }
        var stem = FinisherSafeKey(fxc);
        var target = Path.Combine(dataFolder, "finishers", stem + ".fin");
        if (!Extract.IsReady(target, "TRFp")) {
            var rc = ConvertFinisherFxc(game, target, fxc, ChromaVariantIndex(chroma));
            if (rc != 0) return rc;
            Versions.Done(target);
        }
        UpsertFinisherIndex(dataFolder, chromaKey, stem);
        return 0;
    }

    public static int ConvertFinisher(DefaultFileProvider game, string output, string chroma, string level) {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        var fxc = FindFinisherFxc(game, chroma, level);
        if (fxc == null) {
            var tmpEmpty = $"{output}.{Environment.ProcessId}.parcial";
            using (var f = new BinaryWriter(File.Create(tmpEmpty))) {
                f.Write("TRFp"u8);
                f.Write(0);
            }
            File.Move(tmpEmpty, output, true);
            Log.Step("Finisher", $"none for {Brief(chroma)}");
            return 0;
        }
        return ConvertFinisherFxc(game, output, fxc, ChromaVariantIndex(chroma));
    }

    public static int ConvertFinisherFxc(DefaultFileProvider game, string output, string fxc, int variant = 0) {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        var tmp = $"{output}.{Environment.ProcessId}.parcial";
        Log.Step("Finisher found", fxc);
        var wObj = new Weapon(game);
        wObj.mats.Largest = 1024;
        var part = new Effects(game, variant);
        var addedPs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var sounds = new List<string>();
        var soundSeen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        bool hideCorpse = true;
        bool foundHideCorpse = false;
        float hideCorpseTime = 1.15f;
        bool foundHideTime = false;
        float victimPlayRate = 1.0f;
        string? victimAnimPkg = null;
        float skyDim = 0.20f;

        var skelProps = new List<(string MeshPkg, string? AnimPkg, Pose Local, float Delay)>();
        var staticProps = new List<(string MeshPkg, string[] Overrides, Pose Local, float Delay)>();
        var seenComps = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void AddParticle(string pkg, double[] pos, double[] rot, double[] scale, float lag) {
            if (!addedPs.Add(pkg) || !game.TryLoadPackage(pkg, out var p)) return;
            if (!p.GetExports().Any(e => e.ExportType == "ParticleSystem")) return;
            part.Newer("finisher", pkg, "", pos, rot, scale, 0, Math.Max(0f, lag));
        }

        void AddSound(string name) {
            if (string.IsNullOrEmpty(name)) return;
            if (soundSeen.Add(name)) sounds.Add(name);
        }

        static bool IsHelperMesh(string compName, string meshPkg) {
            var cn = compName.ToLowerInvariant();
            var mn = Brief(meshPkg).ToLowerInvariant();
            return cn.Contains("occluder") || cn.Contains("rendertarget") || cn.Contains("rangemarker")
                || cn.Contains("trigger") || cn.Contains("collider") || mn == "sphere" || mn == "cube"
                || mn == "plane" || mn == "cylinder";
        }

        static bool TryReadFloat(UObject obj, string name, out float value) {
            value = 0;
            var raw = obj.Properties.FirstOrDefault(p => p.Name.Text == name)?.Tag?.GenericValue;
            if (raw is float f) { value = f; return true; }
            if (raw is double d) { value = (float)d; return true; }
            if (raw is int iv) { value = iv; return true; }
            return false;
        }

        var chain = Stats.Inheritance(Stats.Standard(game, fxc));
        foreach (var o in chain) {
            if (!foundHideTime && TryReadFloat(o, "HideCorpseTime", out var hct) && hct > 0f) {
                hideCorpseTime = hct;
                foundHideTime = true;
            }
            if (!foundHideCorpse && o.TryGetValue(out bool hc, "HideCorpse")) {
                hideCorpse = hc;
                foundHideCorpse = true;
            }

            if (o.Owner == null) continue;
            foreach (var e in o.Owner.GetExports()) {
                // Victim body animation component (closest child blueprint wins)
                if (victimAnimPkg == null && e.ExportType.StartsWith("Comp_FXC_PlayAnimation_", StringComparison.OrdinalIgnoreCase)
                    && e.ExportType.Contains("ShooterCharacter", StringComparison.OrdinalIgnoreCase)) {
                    if (Stats.Package(Stats.Value([e], "3P_Animation")) is {} animPkg && game.TryLoadPackage(animPkg, out _)) {
                        victimAnimPkg = animPkg;
                        if (TryReadFloat(e, "3P_PlayRate", out var pr) && pr > 0.05f) victimPlayRate = pr;
                    }
                }
                if (e.ExportType == "PostProcessComponent" && e.GetOrDefault("bVisible", true)) skyDim = 0.30f;

                float lag = 0;
                double[] pos = [0, 0, 0], rot = [0, 0, 0, 1], scale = [1, 1, 1];
                if (TryReadFloat(e, "DelayBeforeAutoStart", out var d0)) lag = d0;
                else if (TryReadFloat(e, "InitialDelay", out var d1)) lag = d1;
                else if (TryReadFloat(e, "Delay", out var d2)) lag = d2;
                var locV = Vector3.Zero;
                var rotQ = Quaternion.Identity;
                var scV = Vector3.One;
                if (e.TryGetValue(out FVector loc, "RelativeLocation")) {
                    pos = [loc.X, loc.Y, loc.Z];
                    locV = new((float)loc.X, (float)loc.Y, (float)loc.Z);
                }
                if (e.TryGetValue(out FRotator r, "RelativeRotation")) {
                    var q = r.Quaternion();
                    rot = [q.X, q.Y, q.Z, q.W];
                    rotQ = new((float)q.X, (float)q.Y, (float)q.Z, (float)q.W);
                }
                if (e.TryGetValue(out FVector sc, "RelativeScale3D")) {
                    scale = [sc.X, sc.Y, sc.Z];
                    scV = new((float)sc.X, (float)sc.Y, (float)sc.Z);
                }

                // Visible animated SkeletalMeshComponent props (e.g. DemonStone chains, Reaver hand, etc.)
                if (e.ExportType == "SkeletalMeshComponent" && seenComps.Add(e.Name)) {
                    var visible = e.GetOrDefault("bVisible", true) && !e.GetOrDefault("bHiddenInGame", false);
                    var skelPkg = Stats.Package(Stats.Value([e], "SkeletalMesh")) ?? Stats.Package(Stats.Value([e], "SkinnedAsset"));
                    if (visible && skelPkg != null && scV.Length() > 0.05f && game.TryLoadPackage(skelPkg, out _)) {
                        string? animPkg = null;
                        if (Effects.Inside(Stats.Value([e], "AnimationData")) is FStructFallback ad)
                            animPkg = Stats.Package(ad.Properties.FirstOrDefault(p => p.Name.Text == "AnimToPlay")?.Tag?.GenericValue);
                        skelProps.Add((skelPkg, animPkg, new Pose(rotQ, locV, scV), Math.Max(0f, lag)));
                    }
                }

                // Visible StaticMeshComponent props (e.g. Voidborn portal frame)
                if (e.ExportType == "StaticMeshComponent" && seenComps.Add(e.Name)) {
                    var visible = e.GetOrDefault("bVisible", true) && !e.GetOrDefault("bHiddenInGame", false);
                    var smPkg = Stats.Package(Stats.Value([e], "StaticMesh"));
                    if (visible && smPkg != null && scV.Length() > 0.05f && !IsHelperMesh(e.Name, smPkg)
                        && game.TryLoadPackage(smPkg, out var smp) && smp.GetExports().OfType<UStaticMesh>().Any()) {
                        var ovs = new List<string>();
                        if (e.TryGetValue(out FPackageIndex[] ovArr, "OverrideMaterials"))
                            foreach (var ov in ovArr) ovs.Add(ov?.ResolvedObject?.GetPathName() ?? "");
                        staticProps.Add((smPkg, [.. ovs], new Pose(rotQ, locV, scV), Math.Max(0f, lag)));
                    }
                }

                foreach (var prop in e.Properties) {
                    if (Stats.Package(prop.Tag?.GenericValue) is {} refPkg) {
                        var b = Brief(refPkg);
                        if (prop.Name.Text is "Template" or "Particle" or "ParticleSystem" or "Template1P" or "Template3P"
                            || refPkg.Contains("/VFX/", StringComparison.OrdinalIgnoreCase)) {
                            AddParticle(refPkg, pos, rot, scale, lag);
                        }
                        if (b.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && b.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                            AddSound(b);
                    }
                    if (prop.Tag?.GenericValue is UScriptArray arr) {
                        foreach (var item in arr.Properties) {
                            if (Effects.Inside(item.GenericValue) is FStructFallback fs) {
                                foreach (var sp in fs.Properties) {
                                    if (Stats.Package(sp.Tag?.GenericValue) is {} subPkg) {
                                        var sb = Brief(subPkg);
                                        if (subPkg.Contains("/VFX/", StringComparison.OrdinalIgnoreCase))
                                            AddParticle(subPkg, pos, rot, scale, lag);
                                        if (sb.StartsWith("Play_", StringComparison.OrdinalIgnoreCase)
                                            && sb.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                                            AddSound(sb);
                                    }
                                }
                            } else if (Stats.Package(item.GenericValue) is {} subPkg2) {
                                var sb2 = Brief(subPkg2);
                                if (subPkg2.Contains("/VFX/", StringComparison.OrdinalIgnoreCase))
                                    AddParticle(subPkg2, pos, rot, scale, lag);
                                if (sb2.StartsWith("Play_", StringComparison.OrdinalIgnoreCase)
                                    && sb2.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                                    AddSound(sb2);
                            }
                        }
                    }
                }
            }
            if (o.Owner is IoPackage io) {
                foreach (var imp in io.ImportedPackages.Value) {
                    if (imp == null) continue;
                    var b = Brief(imp.Name);
                    if (imp.Name.Contains("/VFX/", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("_MI", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("_MAT", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("_TEX", StringComparison.OrdinalIgnoreCase)) {
                        AddParticle(imp.Name, [0, 0, 0], [0, 0, 0, 1], [1, 1, 1], 0);
                    }
                    if (b.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && b.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                        AddSound(b);
                }
            }
        }

        if (sounds.Count == 0) {
            var segs = fxc.Split('/', StringSplitOptions.RemoveEmptyEntries);
            var theme = segs.Length >= 4 ? segs[3] : "";
            if (!string.IsNullOrEmpty(theme)) {
                var mainBnk = game.Files.Keys.FirstOrDefault(k => k.StartsWith("ShooterGame/Content/WwiseAudio/Event/Play_", StringComparison.OrdinalIgnoreCase)
                    && k.EndsWith(".bnk", StringComparison.OrdinalIgnoreCase)
                    && k.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                    && k.Contains(theme, StringComparison.OrdinalIgnoreCase));
                if (mainBnk != null) AddSound(Path.GetFileNameWithoutExtension(mainBnk));
            }
        }

        // Resolve victim animation on the two TP_Core bodies (male & female)
        UAnimSequence? victimSeq = null;
        Model[]? tpBodies = null;
        if (victimAnimPkg != null) {
            try {
                victimSeq = wObj.ResolveSequence(victimAnimPkg);
                if (victimSeq != null) {
                    tpBodies = Bodies.Select(wObj.Open).ToArray();
                    for (var k = 1; k < tpBodies.Length; k++) tpBodies[k] = Like(tpBodies[0], tpBodies[k]);
                }
            } catch (Exception ex) {
                Log.Step("Finisher victim anim skipped", $"{Brief(victimAnimPkg)}: {ex.Message}");
                victimSeq = null;
            }
        }

        // Serialize animated skeletal props and static props safely (skip any single prop that fails)
        var propBlobs = new List<byte[]>();
        foreach (var (meshPkg, animPkg, local, delay) in skelProps) {
            try {
                var m = wObj.Open(meshPkg);
                var seq = animPkg != null ? wObj.ResolveSequence(animPkg) : null;
                using var ms = new MemoryStream();
                using var pw = new BinaryWriter(ms);
                wObj.Write(pw, m, null, Used(m));
                Write(pw, local);
                pw.Write(delay);
                if (seq != null) {
                    pw.Write(1);
                    WriteClip(pw, seq, [m]);
                } else {
                    pw.Write(0);
                }
                propBlobs.Add(ms.ToArray());
            } catch (Exception ex) {
                Log.Step("Finisher skel prop skipped", $"{Brief(meshPkg)}: {ex.Message}");
            }
        }
        foreach (var (meshPkg, overrides, local, delay) in staticProps) {
            try {
                using var ms = new MemoryStream();
                using var pw = new BinaryWriter(ms);
                wObj.WriteMagazine(pw, meshPkg, overrides, 0);
                // WriteMagazine prepends an int 1; strip the leading 4 bytes so prop format always begins directly with Model
                var raw = ms.ToArray();
                if (raw.Length <= 4) continue;
                using var ms2 = new MemoryStream();
                using var pw2 = new BinaryWriter(ms2);
                pw2.Write(raw, 4, raw.Length - 4);
                Write(pw2, local);
                pw2.Write(delay);
                pw2.Write(0);  // no clip
                propBlobs.Add(ms2.ToArray());
            } catch (Exception ex) {
                Log.Step("Finisher static prop skipped", $"{Brief(meshPkg)}: {ex.Message}");
            }
        }

        using var body = new MemoryStream();
        using var w = new BinaryWriter(body);
        Text(w, Brief(fxc));
        w.Write(hideCorpse ? 1 : 0);
        w.Write(hideCorpseTime);
        w.Write(victimPlayRate);
        w.Write(skyDim);
        if (victimSeq != null && tpBodies != null) {
            w.Write(1);
            w.Write(tpBodies[0].Bones.Length);
            WriteClip(w, victimSeq, tpBodies);
        } else {
            w.Write(0);
        }
        w.Write(propBlobs.Count);
        foreach (var blob in propBlobs) w.Write(blob);
        w.Write(0);  // points
        part.Write(w, Text, wObj.OfParticle, wObj.WriteMesh);
        w.Write(0);  // glows
        w.Write(0);  // variants
        SaveSounds(game, w, sounds);

        using (var f = new BinaryWriter(File.Create(tmp))) {
            f.Write("TRFp"u8);
            f.Write(1);
            Map.WriteMaterials(f, wObj.mats.Textures, wObj.allReady);
            Paints.Write(f, wObj.paints);
            f.Write(body.ToArray());
        }
        File.Move(tmp, output, true);
        Log.Step("Finisher ready", $"{Brief(fxc)}: victimAnim={(victimSeq != null ? Brief(victimAnimPkg!) : "none")} hideAt={hideCorpseTime:F2}s props={propBlobs.Count} ps={addedPs.Count} sounds={sounds.Count} ({new FileInfo(output).Length / 1024} KB)");
        return 0;
    }
}
