using System.Numerics;
using System.Text;
using System.Text.RegularExpressions;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Exports.Animation;
using CUE4Parse.UE4.Assets.Exports.StaticMesh;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.UObject;

// Extracts full world-space weapon finishers from FXC_* finisher blueprints into data/finishers/<stem>.fin:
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
        var m = Regex.Match(b, @"_v(\d+)_", RegexOptions.IgnoreCase);
        if (!m.Success) m = Regex.Match(b, @"_v(\d+)$", RegexOptions.IgnoreCase);
        return m.Success && int.TryParse(m.Groups[1].Value, out var v) ? v : 0;
    }

    static bool IsFinisherAssetPath(string p) {
        if (!p.Contains("/Finishers/", StringComparison.OrdinalIgnoreCase)) return false;
        var b = Brief(p);
        if (!b.StartsWith("FXC_", StringComparison.OrdinalIgnoreCase)) return false;
        if (b.Equals("FXC_Finisher_Base_Victim", StringComparison.OrdinalIgnoreCase)
            || b.Equals("FXC_Finisher_Base_Victim_Master", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_Audio", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_Emote", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_Emote_Base", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_Destructible", StringComparison.OrdinalIgnoreCase))
            return false;
        return true;
    }

    static bool IsArtSubAsset(string p) {
        var b = Brief(p);
        return b.EndsWith("_Art", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_PortalArt", StringComparison.OrdinalIgnoreCase)
            || b.EndsWith("_Portal_Art", StringComparison.OrdinalIgnoreCase)
            || Regex.IsMatch(b, @"_Art_v0?\d+$", RegexOptions.IgnoreCase);
    }

    static bool MatchesVariantSuffix(string p, int variant) =>
        variant > 0 && Regex.IsMatch(Brief(p), $@"(?:_v0?{variant}|VictimV0?{variant})(?:_|$)", RegexOptions.IgnoreCase);

    static string? RedirectFinisherHandler(DefaultFileProvider game, string? fxc) {
        if (string.IsNullOrEmpty(fxc) || !Brief(fxc).Contains("Handler", StringComparison.OrdinalIgnoreCase)) return fxc;
        if (!game.TryLoadPackage(fxc, out _)) return fxc;
        var chain = Stats.Inheritance(Stats.Standard(game, fxc)).ToList();
        foreach (var field in new[] { "Complete Finisher", "Incomplete Finisher" }) {
            if (Stats.Package(Stats.Value(chain, field)) is {} target && IsFinisherAssetPath(target)
                && game.TryLoadPackage(target, out _))
                return target;
        }
        return fxc;
    }

    static string? PickBestFinisher(List<string> candidates, int variant) {
        if (candidates.Count == 0) return null;
        var distinct = candidates.Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        var primary = distinct.Where(p => !IsArtSubAsset(p)).ToList();
        var pool = primary.Count > 0 ? primary : distinct;
        string? Pick(Func<string, bool> pred) => pool.FirstOrDefault(pred);
        if (variant > 0) {
            var exact = Pick(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase) && MatchesVariantSuffix(p, variant))
                ?? Pick(p => MatchesVariantSuffix(p, variant));
            if (exact != null) return exact;
        }
        return Pick(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase) && !Regex.IsMatch(Brief(p), @"_v0?[1-9](?:_|$)", RegexOptions.IgnoreCase))
            ?? Pick(p => p.Contains("Victim", StringComparison.OrdinalIgnoreCase))
            ?? Pick(p => !Regex.IsMatch(Brief(p), @"_v0?[1-9](?:_|$)", RegexOptions.IgnoreCase))
            ?? pool[0];
    }

    static string? FindFinisherFxc(DefaultFileProvider game, string chroma, string level) {
        var variant = ChromaVariantIndex(chroma);
        var candidates = new List<string>();
        void ScanPackage(string pkg) {
            if (string.IsNullOrEmpty(pkg) || !game.TryLoadPackage(pkg, out _)) return;
            var chain = Stats.Inheritance(Stats.Standard(game, pkg));
            foreach (var o in chain) {
                foreach (var prop in o.Properties) {
                    var pname = prop.Name.Text;
                    if (pname.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                        || pname.Contains("DeathReaction", StringComparison.OrdinalIgnoreCase)) {
                        if (Stats.Package(prop.Tag?.GenericValue) is {} hit && IsFinisherAssetPath(hit)) candidates.Add(hit);
                    }
                    if (pname is "EffectContainerOverrides" or "EffectOverrides") {
                        foreach (var (k, v) in Effects.Map(prop.Tag?.GenericValue))
                            if ((k.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                                || (Stats.Package(v) is {} vp && IsFinisherAssetPath(vp)))
                                && Stats.Package(v) is {} to && IsFinisherAssetPath(to))
                                candidates.Add(to);
                    }
                }
                if (o.Owner is IoPackage io) {
                    foreach (var imp in io.ImportedPackages.Value) {
                        if (imp == null) continue;
                        if (IsFinisherAssetPath(imp.Name)) candidates.Add(imp.Name);
                        if (imp.Name.Contains("Finisher", StringComparison.OrdinalIgnoreCase)
                            && !IsFinisherAssetPath(imp.Name) && game.TryLoadPackage(imp.Name, out var sub) && sub is IoPackage subIo) {
                            foreach (var imp2 in subIo.ImportedPackages.Value)
                                if (imp2 != null && IsFinisherAssetPath(imp2.Name)) candidates.Add(imp2.Name);
                        }
                    }
                }
            }
        }

        ScanPackage(chroma);
        ScanPackage(level);

        if (candidates.Count > 0)
            return RedirectFinisherHandler(game, PickBestFinisher(candidates, variant));

        var parts = chroma.Split('/', StringSplitOptions.RemoveEmptyEntries);
        foreach (var seg in parts.Reverse()) {
            if (seg.Equals("Chromas", StringComparison.OrdinalIgnoreCase) || seg.Contains("_Chroma", StringComparison.OrdinalIgnoreCase)
                || seg.Equals("Standard", StringComparison.OrdinalIgnoreCase) || seg.Equals("Guns", StringComparison.OrdinalIgnoreCase))
                continue;
            var prefix = $"ShooterGame/Content/Equippables/Finishers/{seg}/";
            var matches = game.Files.Keys.Where(k => k.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
                && k.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase)
                && Path.GetFileName(k).StartsWith("FXC_", StringComparison.OrdinalIgnoreCase))
                .Select(k => "/Game" + k["ShooterGame/Content".Length..^".uasset".Length])
                .Where(IsFinisherAssetPath)
                .ToList();
            if (matches.Count == 0) continue;
            return RedirectFinisherHandler(game, PickBestFinisher(matches, variant));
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
        var psPackages = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var sounds = new List<string>();
        var soundSeen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        bool hideCorpse = true;
        bool foundHideCorpse = false;
        float hideCorpseTime = 1.15f;
        bool foundHideTime = false;
        float victimPlayRate = 1.0f;
        string? victimAnimPkg = null;
        float skyDim = 0.20f;

        var skelProps = new List<(string MeshPkg, string? AnimPkg, string[] Overrides, Pose Local, float Delay)>();
        var staticProps = new List<(string MeshPkg, string[] Overrides, Pose Local, float Delay)>();

        bool IsParticlePackage(string pkg) {
            if (string.IsNullOrEmpty(pkg) || !game.TryLoadPackage(pkg, out var p)) return false;
            return p.GetExports().Any(e => e.ExportType == "ParticleSystem");
        }

        void AddParticle(string pkg, string point, double[] pos, double[] rot, double[] scale, float lag,
            object? color = null, object? swaps = null) {
            if (string.IsNullOrEmpty(pkg) || !IsParticlePackage(pkg)) return;
            var dedup = $"{pkg}|{point}|{Math.Round(lag, 2)}|{Math.Round(pos[0])},{Math.Round(pos[1])},{Math.Round(pos[2])}";
            if (!addedPs.Add(dedup)) return;
            psPackages.Add(pkg);
            part.Newer("finisher", pkg, point, pos, rot, scale, 0, Math.Max(0f, lag), -1, null, color, swaps, variant > 0);
        }

        void AddSound(string name) {
            if (string.IsNullOrEmpty(name)) return;
            if (soundSeen.Add(name)) sounds.Add(name);
        }

        static bool IsPreviewOrHelperMesh(string compName, string meshPkg, string[] overrides, bool hiddenInGame) {
            var cn = compName.ToLowerInvariant();
            var mn = Brief(meshPkg).ToLowerInvariant();
            if (cn.Contains("occluder") || cn.Contains("rendertarget") || cn.Contains("rangemarker")
                || cn.Contains("trigger") || cn.Contains("collider") || cn.Contains("capturemodel")
                || cn.Contains("zpass") || cn.Contains("original body"))
                return true;
            if (mn.Contains("filpcubeplane") || mn.Contains("filpzpassplane") || mn == "skeletalcube"
                || mn.StartsWith("tp_hunter_") || mn.StartsWith("tp_core_newbase") || mn.StartsWith("tp_core_newfemale"))
                return true;
            if ((mn == "sphere" || mn == "cube" || mn == "plane" || mn == "cylinder")
                && (hiddenInGame || overrides.Length == 0 || overrides.All(string.IsNullOrEmpty)))
                return true;
            return false;
        }

        static bool TryReadFloatVal(object? raw, out float value) {
            value = 0;
            raw = Effects.Inside(raw);
            if (raw is float f) { value = f; return true; }
            if (raw is double d) { value = (float)d; return true; }
            if (raw is int iv) { value = iv; return true; }
            return false;
        }

        static bool TryReadFloat(IEnumerable<UObject> objs, string name, out float value) {
            foreach (var obj in objs) {
                var raw = obj.Properties.FirstOrDefault(p => p.Name.Text.Equals(name, StringComparison.OrdinalIgnoreCase))?.Tag?.GenericValue;
                if (TryReadFloatVal(raw, out value)) return true;
            }
            value = 0;
            return false;
        }

        static bool ReadBool(IEnumerable<UObject> objs, string name, bool def) {
            foreach (var obj in objs)
                if (obj.TryGetValue(out bool v, name)) return v;
            return def;
        }

        static Vector3 ReadVec3(IEnumerable<UObject> objs, string name, Vector3 def) {
            foreach (var obj in objs)
                if (obj.TryGetValue(out FVector v, name)) return new((float)v.X, (float)v.Y, (float)v.Z);
            return def;
        }

        static Quaternion ReadRotQ(IEnumerable<UObject> objs, string name) {
            foreach (var obj in objs)
                if (obj.TryGetValue(out FRotator r, name)) {
                    var q = r.Quaternion();
                    return new((float)q.X, (float)q.Y, (float)q.Z, (float)q.W);
                }
            return Quaternion.Identity;
        }

        static string[] ReadOverrides(IEnumerable<UObject> objs) {
            string[] best = [];
            foreach (var obj in objs) {
                if (!obj.TryGetValue(out FPackageIndex[] ovArr, "OverrideMaterials") || ovArr.Length == 0) continue;
                if (best.Length < ovArr.Length) Array.Resize(ref best, ovArr.Length);
                for (var i = 0; i < ovArr.Length; i++) {
                    if (string.IsNullOrEmpty(best[i])) {
                        var p = ovArr[i]?.ResolvedObject?.GetPathName() ?? "";
                        if (!string.IsNullOrEmpty(p)) best[i] = p;
                    }
                }
            }
            return best;
        }

        static double[] VecToArr(object? raw, double def) => Effects.Inside(raw) switch {
            FVector v => [v.X, v.Y, v.Z],
            _ => [def, def, def]
        };

        static double[] RotToQuatArr(object? raw) => Effects.Inside(raw) switch {
            FQuat q => [q.X, q.Y, q.Z, q.W],
            FRotator r => r.Quaternion() is var q ? [q.X, q.Y, q.Z, q.W] : [0, 0, 0, 1],
            _ => [0, 0, 0, 1]
        };

        void ReadParticleInfoStruct(FStructFallback fs, string targetPrefix, float lag, double[] fallbackPos) {
            var psPkg = Stats.Package(Effects.Field(fs, "Particle"))
                ?? Stats.Package(Effects.Field(fs, "ParticleSystem"))
                ?? Stats.Package(Effects.Field(fs, "Template"));
            if (psPkg == null) return;
            var attach = Effects.Name(Effects.Field(fs, "VFXAttachPoint"));
            if (attach == "None") attach = "";
            var pt = !string.IsNullOrEmpty(attach) && !string.IsNullOrEmpty(targetPrefix) ? $"{targetPrefix}>{attach}" : attach;
            double[] loc = Effects.Field(fs, "ParticleSpawnLocationOffset") is {} l0 ? VecToArr(l0, 0) : fallbackPos;
            double[] rot = Effects.Field(fs, "ParticleSpawnRotationOffset") is {} r0 ? RotToQuatArr(r0) : [0, 0, 0, 1];
            double[] sc = Effects.Field(fs, "Scale") is {} s0 ? VecToArr(s0, 1) : [1, 1, 1];
            var col = Effects.Field(fs, "Variant") ?? Effects.Field(fs, "VariantColor");
            var sw = Effects.Field(fs, "ParticleOverrides");
            AddParticle(psPkg, pt, loc, rot, sc, lag, col, sw);
        }

        // Extracts timed AnimNotify particle effects (PlayParticle_Notify_C, PlayParticle_FinisherObject_Notify_C,
        // AnimNotify_PlayParticleEffect, AnimNotifyState_TimedParticleEffect) from a Montage and/or AnimSequence.
        var scannedAnims = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        void CollectAnimNotifies(string? animPkg, string targetPrefix, float baseDelay) {
            if (string.IsNullOrEmpty(animPkg) || !scannedAnims.Add($"{animPkg}|{targetPrefix}")
                || !game.TryLoadPackage(animPkg, out var pkg)) return;
            var subSeqs = new List<string>();
            foreach (var exp in pkg.GetExports()) {
                // Discover underlying AnimSequences inside a Montage's SlotAnimTracks
                if (exp.Properties.FirstOrDefault(p => p.Name.Text == "SlotAnimTracks")?.Tag?.GenericValue is UScriptArray tracks) {
                    foreach (var tr in tracks.Properties) {
                        if (Effects.Inside(tr.GenericValue) is not FStructFallback tf) continue;
                        if (tf.Properties.FirstOrDefault(p => p.Name.Text == "AnimTrack")?.Tag?.GenericValue is FStructFallback at
                            && at.Properties.FirstOrDefault(p => p.Name.Text == "AnimSegments")?.Tag?.GenericValue is UScriptArray segs) {
                            foreach (var sg in segs.Properties)
                                if (Effects.Inside(sg.GenericValue) is FStructFallback sf
                                    && Stats.Package(sf.Properties.FirstOrDefault(p => p.Name.Text == "AnimReference")?.Tag?.GenericValue) is {} seqPkg)
                                    subSeqs.Add(seqPkg);
                        }
                    }
                }
                if (exp.Properties.FirstOrDefault(p => p.Name.Text == "Notifies")?.Tag?.GenericValue is not UScriptArray notifies) continue;
                foreach (var nItem in notifies.Properties) {
                    if (Effects.Inside(nItem.GenericValue) is not FStructFallback nf) continue;
                    float trig = 0f;
                    if (TryReadFloatVal(nf.Properties.FirstOrDefault(p => p.Name.Text == "LinkValue")?.Tag?.GenericValue, out var lv)) trig = lv;
                    else if (TryReadFloatVal(nf.Properties.FirstOrDefault(p => p.Name.Text == "SegmentBeginTime")?.Tag?.GenericValue, out var sb)) trig = sb;
                    float lag = Math.Max(0f, baseDelay + trig);

                    UObject? nObj = (nf.Properties.FirstOrDefault(p => p.Name.Text == "Notify")?.Tag?.GenericValue as FPackageIndex)?.Load()
                        ?? (nf.Properties.FirstOrDefault(p => p.Name.Text == "NotifyStateClass")?.Tag?.GenericValue as FPackageIndex)?.Load();
                    if (nObj == null) continue;

                    // 1) Riot PlayParticle_Notify_C: has "Particle Info" struct array
                    if (nObj.Properties.FirstOrDefault(p => p.Name.Text is "Particle Info" or "ParticleInfo")?.Tag?.GenericValue is UScriptArray pArr) {
                        foreach (var pItem in pArr.Properties)
                            if (Effects.Inside(pItem.GenericValue) is FStructFallback pfs)
                                ReadParticleInfoStruct(pfs, targetPrefix, lag, [0, 0, 0]);
                        continue;
                    }

                    // 2) PlayParticle_FinisherObject_Notify_C / UE AnimNotify_PlayParticleEffect / AnimNotifyState_TimedParticleEffect
                    var tpl = Stats.Package(nObj.Properties.FirstOrDefault(p =>
                        p.Name.Text is "PSTemplate" or "Particle Template" or "ParticleTemplate" or "Template" or "Particle")?.Tag?.GenericValue);
                    if (tpl != null) {
                        var sock = Effects.Name(nObj.Properties.FirstOrDefault(p =>
                            p.Name.Text is "SocketName" or "Socket Name" or "Attach Point" or "VFXAttachPoint")?.Tag?.GenericValue);
                        if (sock == "None") sock = "";
                        var pt = !string.IsNullOrEmpty(sock) && !string.IsNullOrEmpty(targetPrefix) ? $"{targetPrefix}>{sock}" : sock;
                        var loc = VecToArr(nObj.Properties.FirstOrDefault(p =>
                            p.Name.Text is "LocationOffset" or "Location Offset")?.Tag?.GenericValue, 0);
                        var rot = RotToQuatArr(nObj.Properties.FirstOrDefault(p =>
                            p.Name.Text is "RotationOffset" or "Rotation Offset")?.Tag?.GenericValue);
                        var sc = VecToArr(nObj.Properties.FirstOrDefault(p => p.Name.Text == "Scale")?.Tag?.GenericValue, 1);
                        AddParticle(tpl, pt, loc, rot, sc, lag);
                    }
                }
            }
            foreach (var sub in subSeqs) CollectAnimNotifies(sub, targetPrefix, baseDelay);
        }

        // Walk inheritance chain (child -> parent) and group component overrides by component name so child chroma
        // overrides (OverrideMaterials, AnimationData) merge cleanly with parent SkeletalMesh/StaticMesh/Template/Transform!
        var chain = Stats.Inheritance(Stats.Standard(game, fxc)).ToList();
        var compOrder = new List<string>();
        var compChains = new Dictionary<string, List<UObject>>(StringComparer.OrdinalIgnoreCase);

        foreach (var o in chain) {
            if (!foundHideTime && TryReadFloat([o], "HideCorpseTime", out var hct) && hct > 0f) {
                hideCorpseTime = hct;
                foundHideTime = true;
            }
            if (!foundHideCorpse && o.TryGetValue(out bool hc, "HideCorpse")) {
                hideCorpse = hc;
                foundHideCorpse = true;
            }
            if (o.Owner == null) continue;
            foreach (var e in o.Owner.GetExports()) {
                if (victimAnimPkg == null && e.ExportType.StartsWith("Comp_FXC_PlayAnimation_", StringComparison.OrdinalIgnoreCase)
                    && e.ExportType.Contains("ShooterCharacter", StringComparison.OrdinalIgnoreCase)) {
                    if (Stats.Package(Stats.Value([e], "3P_Animation")) is {} animPkg && game.TryLoadPackage(animPkg, out _)) {
                        victimAnimPkg = animPkg;
                        if (TryReadFloat([e], "3P_PlayRate", out var pr) && pr > 0.05f) victimPlayRate = pr;
                    }
                }
                if (e.ExportType == "PostProcessComponent" && e.GetOrDefault("bVisible", true)) skyDim = 0.30f;

                if (e.ExportType is "SkeletalMeshComponent" or "StaticMeshComponent" or "ParticleSystemComponent"
                    || e.ExportType.StartsWith("Comp_FXC_Finisher_ObjectSpawner", StringComparison.OrdinalIgnoreCase)) {
                    if (!compChains.TryGetValue(e.Name, out var list)) {
                        compOrder.Add(e.Name);
                        compChains[e.Name] = list = [];
                    }
                    list.Add(e);
                }

                // Scan sound events on any export
                foreach (var prop in e.Properties) {
                    if (Stats.Package(prop.Tag?.GenericValue) is {} refPkg) {
                        var b = Brief(refPkg);
                        if (b.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && b.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                            AddSound(b);
                    }
                }
            }
        }

        // Process merged components in declaration order (child overrides merged with parent templates)
        foreach (var compName in compOrder) {
            var cc = compChains[compName];
            var type = cc[0].ExportType;
            var locV = ReadVec3(cc, "RelativeLocation", Vector3.Zero);
            var rotQ = ReadRotQ(cc, "RelativeRotation");
            var scV = ReadVec3(cc, "RelativeScale3D", Vector3.One);
            float lag = 0f;
            if (TryReadFloat(cc, "DelayBeforeAutoStart", out var d0)) lag = d0;
            else if (TryReadFloat(cc, "InitialDelay", out var d1)) lag = d1;
            else if (TryReadFloat(cc, "Delay", out var d2)) lag = d2;

            bool visible = ReadBool(cc, "bVisible", true);
            bool hidden = ReadBool(cc, "bHiddenInGame", false);
            var overrides = ReadOverrides(cc);

            if (type == "SkeletalMeshComponent") {
                var skelPkg = Stats.Package(Stats.Value(cc, "SkeletalMesh")) ?? Stats.Package(Stats.Value(cc, "SkinnedAsset"));
                if (visible && !hidden && skelPkg != null && scV.Length() > 0.05f
                    && !IsPreviewOrHelperMesh(compName, skelPkg, overrides, hidden)
                    && game.TryLoadPackage(skelPkg, out _)) {
                    string? animPkg = null;
                    foreach (var ce in cc) {
                        if (Effects.Inside(Stats.Value([ce], "AnimationData")) is FStructFallback ad
                            && Stats.Package(ad.Properties.FirstOrDefault(p => p.Name.Text == "AnimToPlay")?.Tag?.GenericValue) is {} ap) {
                            animPkg = ap;
                            break;
                        }
                    }
                    skelProps.Add((skelPkg, animPkg, overrides, new Pose(rotQ, locV, scV), Math.Max(0f, lag)));
                }
            } else if (type.StartsWith("Comp_FXC_Finisher_ObjectSpawner", StringComparison.OrdinalIgnoreCase)) {
                var skelPkg = Stats.Package(Stats.Value(cc, "Spawned Mesh"));
                var animPkg = Stats.Package(Stats.Value(cc, "Spawned Mesh Montage"))
                    ?? Stats.Package(Stats.Value(cc, "Spawned Mesh Alternate Montage"));
                if (skelPkg != null && game.TryLoadPackage(skelPkg, out _)) {
                    var pos = locV;
                    var rot = rotQ;
                    if (ReadBool(cc, "Use Absolute Distance", false) && TryReadFloat(cc, "Absolute Distance To Target", out var dist) && dist > 1f) {
                        pos = new Vector3(dist, 0f, 0f);
                        rot = Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI);
                    }
                    if (compName.Contains("Demon", StringComparison.OrdinalIgnoreCase) && TryReadFloat(chain, "Demon Spawn Time Delay", out var demonLag))
                        lag = Math.Max(lag, demonLag);
                    skelProps.Add((skelPkg, animPkg, overrides, new Pose(rot, pos, scV), Math.Max(0f, lag)));
                }
            } else if (type == "StaticMeshComponent") {
                var smPkg = Stats.Package(Stats.Value(cc, "StaticMesh"));
                if (visible && !hidden && smPkg != null && scV.Length() > 0.05f
                    && !IsPreviewOrHelperMesh(compName, smPkg, overrides, hidden)
                    && game.TryLoadPackage(smPkg, out var smp) && smp.GetExports().OfType<UStaticMesh>().Any()) {
                    staticProps.Add((smPkg, overrides, new Pose(rotQ, locV, scV), Math.Max(0f, lag)));
                }
            } else if (type == "ParticleSystemComponent") {
                if (compName.Contains("Preload", StringComparison.OrdinalIgnoreCase) && hidden) continue;
                var tpl = Stats.Package(Stats.Value(cc, "Template"));
                if (tpl != null) {
                    if (compName.Contains("Orb", StringComparison.OrdinalIgnoreCase) && TryReadFloat(chain, "Orb Idle Delay", out var orbLag))
                        lag = Math.Max(lag, orbLag);
                    else if (compName.Contains("Candle", StringComparison.OrdinalIgnoreCase) && TryReadFloat(chain, "Candle Sequence Delay", out var cLag))
                        lag = Math.Max(lag, cLag);
                    else if (compName.Contains("Eye", StringComparison.OrdinalIgnoreCase) && TryReadFloat(chain, "Demon Eye Effects Activate Delay", out var eLag))
                        lag = Math.Max(lag, eLag);
                    else if (compName.Contains("Tree", StringComparison.OrdinalIgnoreCase) && TryReadFloat(chain, "Environment Trees Activate Delay", out var tLag))
                        lag = Math.Max(lag, tLag);
                    AddParticle(tpl, "", [locV.X, locV.Y, locV.Z], [rotQ.X, rotQ.Y, rotQ.Z, rotQ.W], [scV.X, scV.Y, scV.Z], lag);
                }
            }
        }

        // Scan Default__ properties & struct arrays (ParticleArray, Particle System, VFX Spawn, VFX_Clouds, etc.)
        var defaultRelLoc = ReadVec3(chain, "VFX_Relativel_Location", Vector3.Zero);
        foreach (var o in chain) {
            foreach (var prop in o.Properties) {
                if (Stats.Package(prop.Tag?.GenericValue) is {} refPkg) {
                    var b = Brief(refPkg);
                    if (b.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && b.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                        AddSound(b);
                    else if (IsParticlePackage(refPkg)) {
                        double[] pLoc = [0, 0, 0];
                        if (prop.Name.Text.Contains("Water", StringComparison.OrdinalIgnoreCase)
                            || prop.Name.Text.Equals("VFX Spawn", StringComparison.OrdinalIgnoreCase)
                            || prop.Name.Text.Equals("VFX Destroy", StringComparison.OrdinalIgnoreCase))
                            pLoc = [defaultRelLoc.X, defaultRelLoc.Y, defaultRelLoc.Z];
                        AddParticle(refPkg, "", pLoc, [0, 0, 0, 1], [1, 1, 1], 0f);
                    }
                }
                if (prop.Tag?.GenericValue is UScriptArray arr) {
                    foreach (var item in arr.Properties) {
                        if (Effects.Inside(item.GenericValue) is FStructFallback fs) {
                            ReadParticleInfoStruct(fs, "", 0f, [0, 0, 0]);
                            foreach (var sp in fs.Properties) {
                                if (Stats.Package(sp.Tag?.GenericValue) is {} subPkg) {
                                    var sb = Brief(subPkg);
                                    if (sb.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && sb.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                                        AddSound(sb);
                                    else if (IsParticlePackage(subPkg))
                                        AddParticle(subPkg, "", [0, 0, 0], [0, 0, 0, 1], [1, 1, 1], 0f);
                                }
                            }
                        } else if (Stats.Package(item.GenericValue) is {} subPkg2) {
                            var sb2 = Brief(subPkg2);
                            if (sb2.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && sb2.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                                AddSound(sb2);
                            else if (IsParticlePackage(subPkg2))
                                AddParticle(subPkg2, "", [0, 0, 0], [0, 0, 0, 1], [1, 1, 1], 0f);
                        }
                    }
                }
            }
            if (o.Owner is IoPackage io) {
                foreach (var imp in io.ImportedPackages.Value) {
                    if (imp == null) continue;
                    var b = Brief(imp.Name);
                    if (b.StartsWith("Play_", StringComparison.OrdinalIgnoreCase) && b.Contains("Finisher", StringComparison.OrdinalIgnoreCase))
                        AddSound(b);
                    else if (!psPackages.Contains(imp.Name)
                        && !b.EndsWith("_MI", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("_MAT", StringComparison.OrdinalIgnoreCase)
                        && !b.EndsWith("_TEX", StringComparison.OrdinalIgnoreCase)
                        && (imp.Name.Contains("/VFX/", StringComparison.OrdinalIgnoreCase)
                            || b.Contains("_VFX", StringComparison.OrdinalIgnoreCase)
                            || b.EndsWith("_PS", StringComparison.OrdinalIgnoreCase)
                            || b.StartsWith("VFX_", StringComparison.OrdinalIgnoreCase)
                            || b.StartsWith("P_", StringComparison.OrdinalIgnoreCase))
                        && IsParticlePackage(imp.Name)) {
                        AddParticle(imp.Name, "", [0, 0, 0], [0, 0, 0, 1], [1, 1, 1], 0f);
                    }
                }
            }
        }

        // Collect timed AnimNotify VFX from victim montage/sequence & every skeletal prop's montage/sequence!
        CollectAnimNotifies(victimAnimPkg, "victim", 0f);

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

        // Serialize animated skeletal props (with OverrideMaterials + prop AnimNotifies) and static props (with rigid DXBC Paints!)
        var propBlobs = new List<byte[]>();
        foreach (var (meshPkg, animPkg, overrides, local, delay) in skelProps) {
            try {
                var m = wObj.Open(meshPkg);
                var seq = animPkg != null ? wObj.ResolveSequence(animPkg) : null;
                var propIdx = propBlobs.Count;
                if (animPkg != null) CollectAnimNotifies(animPkg, $"prop{propIdx}", delay);
                using var ms = new MemoryStream();
                using var pw = new BinaryWriter(ms);
                wObj.Write(pw, m, overrides.Length > 0 ? overrides : null);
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
                // from=10 sets rigid:true so static meshes & sky domes compile real FLocalVertexFactory DXBC Paints!
                wObj.WriteMagazine(pw, meshPkg, overrides, 10);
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

        // Finisher skybox/skydome materials default to Opacity=0 because UE animates them via Blueprint Timeline.
        for (var i = 0; i < wObj.allReady.Count && i < wObj.paints.Count; i++) {
            var matName = wObj.allReady[i].Name;
            if (!matName.Contains("SkyBox", StringComparison.OrdinalIgnoreCase)
                && !matName.Contains("SkyDome", StringComparison.OrdinalIgnoreCase)
                && !matName.Contains("Sky_Dome", StringComparison.OrdinalIgnoreCase))
                continue;
            var pt = wObj.paints[i];
            if (pt?.Rebuild == null) continue;
            if (pt.Number?.Invoke("Opacity") is <= 0.01f) {
                var rebuilt = pt.Rebuild(new Dictionary<string, float> { ["Opacity"] = 1.0f }, []);
                wObj.paints[i] = pt with { Stats = rebuilt };
            }
        }

        using (var f = new BinaryWriter(File.Create(tmp))) {
            f.Write("TRFp"u8);
            f.Write(1);
            Map.WriteMaterials(f, wObj.mats.Textures, wObj.allReady);
            Paints.Write(f, wObj.paints);
            f.Write(body.ToArray());
        }
        File.Move(tmp, output, true);
        Log.Step("Finisher ready", $"{Brief(fxc)}: victimAnim={(victimSeq != null ? Brief(victimAnimPkg!) : "none")} hideAt={hideCorpseTime:F2}s props={propBlobs.Count} ps={psPackages.Count} places={addedPs.Count} sounds={sounds.Count} ({new FileInfo(output).Length / 1024} KB)");
        return 0;
    }
}
