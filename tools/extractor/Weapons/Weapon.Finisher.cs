using System.Text;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.UObject;

// Extracts world-space weapon finisher VFX (Cascade particle systems + UE DXBC shaders) and Wwise audio
// from a skin's FXC_Finisher_*_Victim blueprint. Goes only to the local data/finishers folder.
// Format: "TRFn"; int hasFinisher (0 or 1); if 1: string fxcName; Map.WriteMaterials; Paints.Write;
// WeaponEffects (0 points, Effects.Write, 0 glows, 0 variants); SaveSounds.
sealed partial class Weapon {
    static int ChromaVariantIndex(string? chroma) {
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

        // 1) Inspect properties, EffectContainerOverrides, and direct imports on chroma first, then level.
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
                        // Also check 1 hop via KillBannerData / Finisher component packages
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

        // 2) Prefer Victim blueprint and matching chroma variant suffix (_V1/_V2/_V3).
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

        // 3) Fallback: match skin theme folder name against ShooterGame/Content/Equippables/Finishers/<Theme>/FXC_Finisher_*_Victim*.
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

    public static int ConvertFinisher(DefaultFileProvider game, string output, string chroma, string level) {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        var fxc = FindFinisherFxc(game, chroma, level);
        var tmp = output + ".parcial";
        if (fxc == null) {
            using (var f = new BinaryWriter(File.Create(tmp))) {
                f.Write("TRFn"u8);
                f.Write(0);
            }
            File.Move(tmp, output, true);
            Log.Step("Finisher", $"none for {Brief(chroma)}");
            return 0;
        }

        Log.Step("Finisher found", fxc);
        var wObj = new Weapon(game);
        wObj.mats.Largest = 1024;
        var variant = ChromaVariantIndex(chroma);
        var part = new Effects(game, variant);
        var addedPs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var sounds = new List<string>();
        var soundSeen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void AddParticle(string pkg, double[] pos, double[] rot, double[] scale, float lag) {
            if (!addedPs.Add(pkg) || !game.TryLoadPackage(pkg, out var p)) return;
            if (!p.GetExports().Any(e => e.ExportType == "ParticleSystem")) return;
            part.Newer("finisher", pkg, "", pos, rot, scale, 0, Math.Max(0f, lag));
        }

        void AddSound(string name) {
            if (string.IsNullOrEmpty(name)) return;
            if (soundSeen.Add(name)) sounds.Add(name);
        }

        var chain = Stats.Inheritance(Stats.Standard(game, fxc));
        foreach (var o in chain) {
            if (o.Owner == null) continue;
            foreach (var e in o.Owner.GetExports()) {
                // Component-attached Cascade ParticleSystems with transform & delay
                float lag = 0;
                double[] pos = [0, 0, 0], rot = [0, 0, 0, 1], scale = [1, 1, 1];
                if (e.TryGetValue(out float d0, "DelayBeforeAutoStart")) lag = d0;
                else if (e.TryGetValue(out float d1, "InitialDelay")) lag = d1;
                else if (e.TryGetValue(out float d2, "Delay")) lag = d2;
                if (e.TryGetValue(out FVector loc, "RelativeLocation")) pos = [loc.X, loc.Y, loc.Z];
                if (e.TryGetValue(out FRotator r, "RelativeRotation")) {
                    var q = r.Quaternion();
                    rot = [q.X, q.Y, q.Z, q.W];
                }
                if (e.TryGetValue(out FVector sc, "RelativeScale3D")) scale = [sc.X, sc.Y, sc.Z];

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
            // Also sweep direct IoPackage imports for any Cascade ParticleSystem & Finisher Wwise events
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

        // Fallback: if no sound event was explicitly attached, match Play_Wp_Finisher_<Theme> in WwiseAudio/Event/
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

        using var body = new MemoryStream();
        using var w = new BinaryWriter(body);
        Text(w, Brief(fxc));
        w.Write(0);  // points
        part.Write(w, Text, wObj.OfParticle, wObj.WriteMesh);
        w.Write(0);  // glows
        w.Write(0);  // variants
        SaveSounds(game, w, sounds);

        using (var f = new BinaryWriter(File.Create(tmp))) {
            f.Write("TRFn"u8);
            f.Write(1);
            Map.WriteMaterials(f, wObj.mats.Textures, wObj.allReady);
            Paints.Write(f, wObj.paints);
            f.Write(body.ToArray());
        }
        File.Move(tmp, output, true);
        Log.Step("Finisher ready", $"{Brief(fxc)}: {addedPs.Count} particle systems, {sounds.Count} sounds, {new FileInfo(output).Length / 1024} KB");
        return 0;
    }
}
