using CUE4Parse.UE4.Assets.Exports.Material;
using CUE4Parse.UE4.Assets.Exports.BuildData;
using CUE4Parse.UE4.Assets.Exports.Component.SplineMesh;
using CUE4Parse.UE4.Assets.Exports.Texture;
using CUE4Parse.UE4.Objects.Core.Misc;
using System.Numerics;
using System.Text;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Exports.Component;
using CUE4Parse.UE4.Assets.Exports.Component.StaticMesh;
using CUE4Parse.UE4.Assets.Exports.StaticMesh;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.Engine;
using CUE4Parse.UE4.Objects.UObject;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.PhysicsEngine;

// Converts a map to the engine's .map format (see Save). The game's units and axes are kept.
sealed partial class Map(DefaultFileProvider game, string code) {
    sealed record Section(int Material, int Start, int Total);
    sealed class Mesh {
        public required string Name;
        public required Vector3[] Pos, Nor;
        public required Vector2[] Uv, LightUv;
        public int Colors, Lod;
        public required uint[] Idx;
        public required Section[] Sections;
        public required string[] Materials;
    }
    // Light: baked lighting texture (-1 none), UV scale and offset and the two scale/add pairs that decode color and direction.
    sealed record Piece(int Mesh, Matrix4x4 M, int[] Materials, int Colors, UTexture2D? Light, Vector4 Uv, Vector4[] Dec,
        UTexture2D? Shadow, byte[] Surfaces, int Part = -1, bool ShowsLife = false, byte Detail = 0);
    // Fog: density, falloff, height, start; color and maximum opacity; color and exponent in the sun's direction. Indirect light:
    // color times intensity of the map's image volume.
    readonly float[] fog = new float[12];
    Vector3 indirectLight = Vector3.One;
    float[][]? reflection;
    readonly List<uint> colors = [];
    readonly Dictionary<FGuid, FMeshMapBuildData> lights = [];
    int StoreColors(FColor[]? c, int n) {
        if (c == null || c.Length != n) return -1;
        var i = colors.Count;
        foreach (var q in c) colors.Add((uint)(q.R | q.G << 8 | q.B << 16 | q.A << 24));
        return i;
    }
    static Vector4 V4(FVector4 v) => new((float)v.X, (float)v.Y, (float)v.Z, (float)v.W);

    readonly List<Mesh> meshes = [];
    readonly Dictionary<string, int> meshIndex = [];
    readonly List<Piece> pieces = [];
    readonly List<string> materials = [];
    readonly Dictionary<string, int> materialIndex = [];
    readonly SortedDictionary<string, int> ignored = [];

    // Dynamic sublevels of other modes or of production stay out.
    static readonly string[] AcceptedDynamics = ["_Mode_BombMode", "_LightingBlockers"];

    readonly List<byte> collisionSurface = [], playerSurface = [], bulletSurface = [];  // surface type (EAresSurfaceType) of each triangle
    readonly Dictionary<string, List<(int Vertices, int Material)>> segments = [];
    readonly Dictionary<string, byte> materialSurface = [];
    // playerOnly: invisible walls bullets go through; bulletOnly: walls the player never touches, because there is an invisible
    // one in front, but that stop bullets and sight
    readonly List<Vector3> collision = [], playerOnly = [], bulletOnly = [];
    readonly List<(Vector3 Min, Vector3 Max)> fallZones = [];
    readonly Dictionary<string, Vector3[]> shapes = [];
    readonly List<(Vector3 Pos, float Yaw, string Type)> spawnPoints = [];
    Vector3 sun = new(-.5f, .35f, .8f), sunColor = Vector3.One;

    void Ignore(string reason) => ignored[reason] = ignored.GetValueOrDefault(reason) + 1;

    static Matrix4x4 Matrix(FTransform t) {
        var q = new Quaternion((float)t.Rotation.X, (float)t.Rotation.Y, (float)t.Rotation.Z, (float)t.Rotation.W);
        return Matrix4x4.CreateScale((float)t.Scale3D.X, (float)t.Scale3D.Y, (float)t.Scale3D.Z)
            * Matrix4x4.CreateFromQuaternion(q) * Matrix4x4.CreateTranslation((float)t.Translation.X, (float)t.Translation.Y,
            (float)t.Translation.Z);
    }

    static Matrix4x4 InWorld(USceneComponent c) {
        var m = Matrix4x4.Identity;
        for (USceneComponent? a = c; a != null; a = a.TryGetValue(out FPackageIndex parent, "AttachParent")
            ? parent.Load<USceneComponent>() : null) {
            var loc = a.GetOrDefault("RelativeLocation", FVector.ZeroVector);
            var rot = a.GetOrDefault("RelativeRotation", FRotator.ZeroRotator);
            m *= Matrix(new FTransform(rot, loc, a.GetOrDefault("RelativeScale3D", FVector.OneVector)));
        }
        return m;
    }

    int Material(string name) {
        if (!materialIndex.TryGetValue(name, out var i)) {
            materialIndex[name] = i = materials.Count;
            materials.Add(name);
        }
        return i;
    }

    int LoadMesh(UStaticMesh sm) {
        var name = sm.GetPathName();
        if (meshIndex.TryGetValue(name, out var isReady)) return isReady;
        var lod = sm.RenderData?.LODs?.FirstOrDefault(l => !l.SkipLod);
        if (lod == null) {
            Ignore("mesh without geometry");
            return meshIndex[name] = -1;
        }
        var v = lod.PositionVertexBuffer!.Verts;
        var uv = lod.VertexBuffer!.UV;
        var ib = lod.IndexBuffer!.Buffer!;
        var idx = new uint[ib.Length];
        for (var i = 0; i < idx.Length; i++) idx[i] = (uint)ib[i];
        var channel = sm.GetOrDefault("LightMapCoordinateIndex", 1);
        meshes.Add(new Mesh { Name = name, Idx = idx, Lod = Array.IndexOf(sm.RenderData!.LODs!, lod),
            Colors = StoreColors(lod.ColorVertexBuffer?.Data, v.Length), LightUv = Array.ConvertAll(uv, u => {
            var q = u.UV[Math.Clamp(channel, 0, u.UV.Length - 1)];
            return new Vector2(q.U, q.V);
        }), Pos = Array.ConvertAll(v, p => new Vector3((float)p.X, (float)p.Y, (float)p.Z)), Nor = Array.ConvertAll(uv, u => {
            FVector n = (FVector)u.Normal[2];
            return new Vector3((float)n.X, (float)n.Y, (float)n.Z);
        }), Uv = Array.ConvertAll(uv, u => new Vector2(u.UV[0].U, u.UV[0].V)),
            Sections = Array.ConvertAll(lod.Sections, s => new Section(s.MaterialIndex, s.FirstIndex, s.NumTriangles * 3)),
            Materials = Array.ConvertAll(sm.Materials, m => m?.ResolvedObject?.GetPathName() ?? "") });
        return meshIndex[name] = meshes.Count - 1;
    }

    // The collision answers of the piece: its own or, when it says so, those of its model. The game only records what differs from the
    // class, and a loose model of the map (StaticMeshActor) uses those of the model until it says otherwise.
    static FStructFallback? Body(UStaticMeshComponent c, UBodySetup body) =>
        c.GetOrDefault("bUseDefaultCollision", c.Outer?.Load()?.ExportType == "StaticMeshActor")
            ? body.GetOrDefault<FStructFallback?>("DefaultInstance") : c.GetOrDefault<FStructFallback?>("BodyInstance");

    // Decides whether the piece blocks the character, from the collision responses recorded in it.
    static bool BlocksPlayer(UStaticMeshComponent c, UBodySetup body) {
        var bi = Body(c, body);
        if (bi == null) return true;
        if (bi.GetOrDefault<FName>("CollisionEnabled").Text is var e && (e.EndsWith("NoCollision") || e.EndsWith("PhysicsOnly")))
            return false;
        if (bi.GetOrDefault<FName>("CollisionProfileName")
            .Text is "NoCollision" or "IgnoreOnlyPawn" or "OverlapOnlyPawn" or "OverlapAll" or "OverlapAllDynamic" or "Trigger")
            return false;
        foreach (var r in bi.GetOrDefault<FStructFallback?>("CollisionResponses")?.GetOrDefault<FStructFallback[]>(
            "ResponseArray", []) ?? [])
            if (r.GetOrDefault<FName>("Channel").Text == "Pawn")
                return r.GetOrDefault<FName>("Response").Text.EndsWith("Block");
        return true;
    }

    // Bullet: the "Weapon" channel blocks by default; only those that say no, or use a profile that ignores it
    // (DefaultEngine.ini), do not block.
    static bool IgnoresBullet(UStaticMeshComponent c, UBodySetup body) {
        var bi = Body(c, body);
        if (bi?.GetOrDefault<FName>("CollisionEnabled").Text is {} e && (e.EndsWith("NoCollision") || e.EndsWith("PhysicsOnly")))
            return true;
        if (bi?.GetOrDefault<FName>("CollisionProfileName")
            .Text is "NoCollision" or "OverlapOnlyPawn" or "OverlapAll" or "OverlapAllDynamic" or "Trigger" or "InvisibleWall" or "InvisibleWallDynamic" or "Ragdoll" or "UI")
            return true;
        return ChannelIgnores(c, body);
    }
    static bool ChannelIgnores(UStaticMeshComponent c, UBodySetup body) =>
        (Body(c, body)?.GetOrDefault<FStructFallback?>("CollisionResponses")?.GetOrDefault<FStructFallback[]>("ResponseArray", []) ?? [])
        .Any(r => r.GetOrDefault<FName>("Channel").Text == "Weapon" && !r.GetOrDefault<FName>("Response").Text.EndsWith("Block"));

    // The corners of every collision triangle go clockwise seen from outside, as in the models: it tells where a bullet comes out.
    static void Outward(List<Vector3> l, int from) {
        if (l.Count == from) return;
        var center = l.Skip(from).Aggregate(Vector3.Add) / (l.Count - from);
        for (var i = from; i + 2 < l.Count; i += 3)
            if (Vector3.Dot(Vector3.Cross(l[i + 1] - l[i], l[i + 2] - l[i]), l[i] - center) > 0) (l[i + 1], l[i + 2]) = (l[i + 2], l[i + 1]);
    }

    // A mirrored piece turns its triangles.
    static IEnumerable<Vector3> Placed(Vector3[] f, Matrix4x4 m) {
        var mirrored = m.GetDeterminant() < 0;
        for (var i = 0; i + 2 < f.Length; i += 3) {
            yield return Vector3.Transform(f[i], m);
            yield return Vector3.Transform(f[mirrored ? i + 2 : i + 1], m);
            yield return Vector3.Transform(f[mirrored ? i + 1 : i + 2], m);
        }
    }

    Vector3[] Shape(UStaticMesh sm, UBodySetup b) {
        var lookupKey = sm.GetPathName();
        if (shapes.TryGetValue(lookupKey, out var f)) return f;
        var l = new List<Vector3>();
        var g = b.AggGeom;
        static Vector3 V(FVector v) => new((float)v.X, (float)v.Y, (float)v.Z);
        if (b.CollisionTraceFlag != ECollisionTraceFlag.CTF_UseComplexAsSimple && g != null) {
            foreach (var x in g.ConvexElems) {
                var m = x.Transform.Scale3D.X == 0 ? Matrix4x4.Identity : Matrix(x.Transform);
                var from = l.Count;
                foreach (var i in x.IndexData) l.Add(Vector3.Transform(V(x.VertexData[i]), m));
                Outward(l, from);
                if (x.IndexData.Length == 0) Ignore("convex without faces");
            }
            foreach (var x in g.BoxElems) {
                var m = Matrix(new FTransform(x.Rotation, x.Center, FVector.OneVector));
                var h = new Vector3(x.X, x.Y, x.Z) / 2;
                int[] q = [0,1,3,0,3,2, 4,7,5,4,6,7, 0,5,1,0,4,5, 2,3,7,2,7,6, 0,2,6,0,6,4, 1,7,3,1,5,7];
                var from = l.Count;
                foreach (var i in q)
                    l.Add(Vector3.Transform(new Vector3((i & 1) != 0 ? h.X : -h.X, (i & 2) != 0 ? h.Y : -h.Y,
                        (i & 4) != 0 ? h.Z : -h.Z), m));
                Outward(l, from);
            }
            if (g.SphereElems.Length + g.SphylElems.Length > 0) Ignore("collision sphere or capsule");
        } else if (sm.RenderData?.LODs is { Length: > 0 } lods) {
            var lod = lods[Math.Clamp(sm.LODForCollision, 0, lods.Length - 1)];
            if (lod.SkipLod) lod = lods.FirstOrDefault(q => !q.SkipLod);
            var parts = segments[lookupKey] = [];
            if (lod != null)
                foreach (var s in lod.Sections)
                    if (s.bEnableCollision) {
                        parts.Add((s.NumTriangles * 3, s.MaterialIndex));
                        for (var i = s.FirstIndex; i < s.FirstIndex + s.NumTriangles * 3; i++)
                            l.Add(V(lod.PositionVertexBuffer!.Verts[(int)lod.IndexBuffer!.Buffer![i]]));
                    }
        }
        return shapes[lookupKey] = [.. l];
    }

    // Surface type, in Unreal's order: what the piece imposes, what the model says, what the material says (climbing the parents)
    // and, with nothing, the default.
    static byte? Surface(FPackageIndex? physical) {
        if (physical is not { IsNull: false } || physical.Load() is not {} o) return null;
        var t = o.GetOrDefault<FName>("SurfaceType").Text ?? "";
        var i = t.LastIndexOf("SurfaceType", StringComparison.Ordinal);
        return i >= 0 && byte.TryParse(t[(i + 11)..], out var n) ? n : (byte)0;
    }
    byte MaterialSurface(UMaterialInterface? m) {
        if (m == null) return 0;
        var name = m.GetPathName();
        if (materialSurface.TryGetValue(name, out var already)) return already;
        byte r = 0;
        UObject? a = m;
        for (var k = 0; k < 12 && a != null; k++) {
            if (Surface(a.GetOrDefault<FPackageIndex?>("PhysMaterial")) is {} q) {
                r = q;
                break;
            }
            a = a.GetOrDefault<FPackageIndex?>("Parent")?.Load();
        }
        return materialSurface[name] = r;
    }
    static UMaterialInterface? MaterialOf(UStaticMeshComponent c, UStaticMesh sm, int i) {
        var per = c.GetOrDefault<FPackageIndex[]>("OverrideMaterials", []);
        if (i < per.Length && per[i] is { IsNull: false } p) return p.Load() as UMaterialInterface;
        return sm.StaticMaterials is {} l && i < l.Length ? l[i].MaterialInterface?.Load() as UMaterialInterface : null;
    }

    // What the piece or its model imposes on every material.
    static byte? Anchored(UStaticMeshComponent c, UBodySetup? b) =>
        Surface(c.GetOrDefault<FStructFallback?>("BodyInstance")?.GetOrDefault<FPackageIndex?>("PhysMaterialOverride"))
        ?? Surface(b?.GetOrDefault<FPackageIndex?>("PhysMaterial"));

    void Collide(UStaticMeshComponent c) {
        var sm = c.GetOrDefault<FPackageIndex?>("StaticMesh")?.Load<UStaticMesh>();
        var b = sm?.BodySetup?.Load<UBodySetup>();
        if (sm == null || b == null || c is USplineMeshComponent) return;
        var player = BlocksPlayer(c, b);
        var bullet = !IgnoresBullet(c, b);
        if (!player && !bullet) return;
        if (c.Outer?.Load()?.GetOrDefault("bActorEnableCollision", true) == false) return;
        if (Environment.GetEnvironmentVariable("EXTRACTOR_CHANNELS") == "1")
            // study: collision responses of each kind of piece
            {
                var bi = Body(c, b);
                Console.WriteLine($"DEFAULT\t{c.Outer?.Load()?.ExportType}\t{c.ExportType}\t{(c.TryGetValue(out bool own, "bUseDefaultCollision") ? own : "absent")}");
                Console.WriteLine(
                    $"CHANNEL\t{c.Outer?.Load()?.ExportType}\t{bi?.GetOrDefault<FName>("CollisionProfileName")} {bi?.GetOrDefault<FName>("CollisionEnabled")} {bi?.GetOrDefault<FName>("ObjectType")}\t"
                    + string.Join(" ", (bi?.GetOrDefault<FStructFallback?>("CollisionResponses")?.GetOrDefault<FStructFallback[]>(
                    "ResponseArray", []) ?? []).Select(r =>
                    $"{r.GetOrDefault<FName>("Channel")}={r.GetOrDefault<FName>("Response").Text.Replace("ECR_", "")}")));
            }
        var f = Shape(sm, b);
        var m = InWorld(c);
        var type = c.Outer?.Load()?.ExportType ?? "";
        if (type.Contains("PlayerKillVolume")) {
            var q = f.Select(v => Vector3.Transform(v, m)).ToArray();
            if (q.Length > 0) fallZones.Add((q.Aggregate(Vector3.Min), q.Aggregate(Vector3.Max)));
            return;
        }
        if (PartOf(c) is var part and >= 0) {
            var on = Anchored(c, b) ?? MaterialSurface(MaterialOf(c, sm, 0));
            this.parts[part].Faces.AddRange(Placed(f, m));
            this.parts[part].Who.AddRange(Enumerable.Repeat((!bullet ? (byte)1 : player ? (byte)0 : (byte)2, on), f.Length / 3));
            return;
        }
        if (type.Contains("StuckPickupVolume") || type is "BombDestination_C" or "BombSpawnLocation_C" or "OrbSpawner_C")
            return;  // zones, not walls
        if (type.Contains("BlockingVolume") && !type.Contains("WeaponBlocking")) bullet = false;
        if (!player && !bullet || !player && sm.Name.Contains("SkyDome")) return;
        var destination = !bullet ? playerOnly : player ? collision : bulletOnly;
        var surfaces = !bullet ? playerSurface : player ? collisionSurface : bulletSurface;
        var anchored = Anchored(c, b);
        var one = new List<byte>();
        if (anchored == null && segments.TryGetValue(sm.GetPathName(), out var parts))
            foreach (var (nv, mat) in parts) {
                var q = MaterialSurface(MaterialOf(c, sm, mat));
                for (var k = 0; k < nv / 3; k++) one.Add(q);
            }
        else {
            var q = anchored ?? MaterialSurface(MaterialOf(c, sm, 0));
            for (var k = 0; k < f.Length / 3; k++) one.Add(q);
        }
        if (c is UInstancedStaticMeshComponent ism)
            foreach (var i in ism.GetInstances()) {
                var mi = Matrix(i.TransformData) * m;
                destination.AddRange(Placed(f, mi));
                surfaces.AddRange(one);
            }
        else {
            destination.AddRange(Placed(f, m));
            surfaces.AddRange(one);
        }
    }

    void ReadLevel(string path, bool startsOnly = false) {
        var name = path[(path.LastIndexOf('/') + 1)..].Split('.')[0];
        var before = pieces.Count;
        foreach (var o in game.LoadPackage(path.Split('.')[0]).GetExports()) {
            if (o.ExportType.Contains("TeamStart") && o.GetOrDefault<FPackageIndex?>(
                "RootComponent")?.Load<USceneComponent>() is {} root) {
                var mm = InWorld(root);
                spawnPoints.Add((mm.Translation - new Vector3(0, 0, 98), MathF.Atan2(mm.M12, mm.M11), o.ExportType));
            }
            if (o.ExportType == "DirectionalLightComponent" && o.Outer?.Load()?.ExportType == "DirectionalLight"
                && o is USceneComponent ls) {
                var mm = InWorld(ls);
                sun = -Vector3.Normalize(new Vector3(mm.M11, mm.M12, mm.M13));
                var k = o.GetOrDefault("LightColor", new FColor(255, 255, 255, 255));
                sunColor = new Vector3(MathF.Pow(k.R / 255f, 2.2f), MathF.Pow(k.G / 255f, 2.2f), MathF.Pow(k.B / 255f, 2.2f));
                Log.Step("Reading the sun", $"direction {sun}, game intensity {o.GetOrDefault("Intensity", 0f)}");
            }
            if (startsOnly) continue;
            if (!skyOnly) ReadSwitch(o);
            if (o.ExportType == "ExponentialHeightFogComponent" && o is USceneComponent nv) {
                var c1 = o.GetOrDefault("FogInscatteringLuminance", new FLinearColor(.447f, .638f, 1, 1));
                var c2 = o.GetOrDefault("DirectionalInscatteringLuminance", new FLinearColor(.25f, .25f, .125f, 1));
                float[] q = [o.GetOrDefault("FogDensity", .02f) / 1000, o.GetOrDefault("FogHeightFalloff", .2f) / 1000,
                    InWorld(nv).M43, o.GetOrDefault("StartDistance", 0f), c1.R, c1.G, c1.B, o.GetOrDefault("FogMaxOpacity", 1f),
                    c2.R, c2.G, c2.B, o.GetOrDefault("DirectionalInscatteringExponent", 4f)];
                q.CopyTo(fog, 0);
                Log.Step("Reading the fog", $"starts at {q[3] / 100:0} m, maximum opacity {q[7]:0.00}");
            }
            if (o.ExportType == "PostProcessVolume" && o.GetOrDefault("bUnbound", false)
                && o.GetOrDefault<FStructFallback?>("Settings") is {} pp) {
                var k = pp.GetOrDefault("IndirectLightingColor", new FLinearColor(1, 1, 1, 1));
                var i = pp.GetOrDefault("IndirectLightingIntensity", 1f);
                indirectLight = new Vector3(k.R, k.G, k.B) * i;
                Log.Step("Reading the color grading", $"scene light x {indirectLight}");
            }
            if (o.ExportType == "SphereReflectionCaptureComponent" && o.Outer?.Load()?.Name.EndsWith("_ENV") == true
                && o.GetOrDefault<FPackageIndex?>("Cubemap")?.Load() is UTextureCube cube) {
                reflection = Reflection.IsReady(game, $"/Game/Maps/{code}/{code}_BuiltData",
                    o.GetOrDefault("MapBuildDataId", default(CUE4Parse.UE4.Objects.Core.Misc.FGuid)))
                    ?? Reflection.Filter(cube, o.GetOrDefault("SourceCubemapAngle", 0f));
                Log.Step("Reading the reflections", $"{cube.Name}: {(reflection == null ? "format not read" : "is ready")}");
            }
            if (o.Outer?.Load()?.ExportType is {} type && (type.Contains("SpawnBarrier") || type.Contains("SoundBarrier"))) {
                Ignore("buy phase barrier");
                continue;
            }
            if (o is not UStaticMeshComponent c) {
                if (!skyOnly && o is USceneComponent lever && o.ExportType == "SkeletalMeshComponent") ReadLever(lever);
                if (o is USceneComponent && o.ExportType is "LandscapeComponent" or "SkeletalMeshComponent" or "BrushComponent")
                    Ignore(o.ExportType);
                continue;
            }
            var owner = c.Outer?.Load();
            if (!skyOnly && name != $"{code}_BVProjectile" && name != $"{code}_Callout_Volumes") Collide(c);
            if (!c.GetOrDefault("bVisible", true) || c.GetOrDefault("bHiddenInGame", false)
                || (owner?.GetOrDefault("bHidden", false) ?? false)) {
                Ignore("invisible in the game");
                continue;
            }
            // Keep Low, Medium, and High DetailMode meshes and tag each piece so runtime quality presets can toggle them instantly.
            byte detailLevel = 0;
            if (c.GetOrDefault<FName>("DetailMode").Text is {} detail && detail.Contains("::DM_")) {
                if (detail.EndsWith("DM_High")) detailLevel = 2;
                else if (detail.EndsWith("DM_Medium")) detailLevel = 1;
            }
            if (o is USplineMeshComponent) {
                Ignore("SplineMeshComponent");
                continue;
            }
            var sm = c.GetOrDefault<FPackageIndex?>("StaticMesh")?.Load<UStaticMesh>();
            if (sm == null) {
                Ignore("component without mesh");
                continue;
            }
            if (skyOnly && !sm.Name.StartsWith("Vista_") && !sm.Name.Contains("SkyDome")) continue;
            var mi = LoadMesh(sm);
            if (mi < 0) continue;
            var swap = c.GetOrDefault<FPackageIndex[]>("OverrideMaterials", []);
            var mats = meshes[mi].Materials.Select((m, i) => Material(i < swap.Length
                && !swap[i].IsNull ? swap[i].ResolvedObject!.GetPathName() : m)).ToArray();
            if (skyOnly && mats.Any(i => materials[i].Contains("Stone_"))) continue;  // loose blocks, to be seen from one side only
            var hard = Anchored(c, sm.BodySetup?.Load<UBodySetup>());
            var surfaces = mats.Select((_, i) => hard ?? MaterialSurface(MaterialOf(c, sm, i))).ToArray();
            var world = InWorld(c);
            var data = c.LODData is {} ld && meshes[mi].Lod < ld.Length ? ld[meshes[mi].Lod] : null;
            var color = StoreColors(data?.OverrideVertexColors?.Data, meshes[mi].Pos.Length);
            if (color < 0) color = meshes[mi].Colors;
            FMeshMapBuildData? ready = null;
            if (c.LODData is { Length: > 0 }) lights.TryGetValue(c.LODData[0].MapBuildDataId, out ready);
            var lm = ready?.LightMap as FLightMap2D;
            var tl = lm?.Textures?[0]?.Load() as UTexture2D;
            var ts = lm?.AOMaterialMaskTexture is { IsNull: false } si ? si.Load() as UTexture2D : null;
            var dec = new Vector4[4];
            var uvl = Vector4.Zero;
            if (tl != null) {
                dec = [V4(lm!.ScaleVectors![0]), V4(lm.AddVectors![0]), V4(lm.ScaleVectors[1]), V4(lm.AddVectors[1])];
                uvl = new((float)lm.CoordinateScale!.Value.X, (float)lm.CoordinateScale.Value.Y,
                    (float)lm.CoordinateBias!.Value.X, (float)lm.CoordinateBias!.Value.Y);
            } else Ignore("piece without baked lighting");
            if (c is UInstancedStaticMeshComponent ism) {
                var pi = ready?.PerInstanceLightmapData ?? [];
                var k = 0;
                foreach (var inst in ism.GetInstances()) {
                    var q = uvl;
                    if (k < pi.Length) (q.Z, q.W) = ((float)pi[k].LightmapUVBias.X, (float)pi[k].LightmapUVBias.Y);
                    k++;
                    pieces.Add(new Piece(mi, Matrix(inst.TransformData) * world, mats, color, tl, q, dec, ts, surfaces, PartOf(c), false, detailLevel));
                }
            } else pieces.Add(new Piece(mi, world, mats, color, tl, uvl, dec, ts, surfaces, PartOf(c), ShowsLife(c), detailLevel));
            if (!skyOnly) SwitchPiece(c, pieces.Count - 1);
        }
        Log.Step("Reading the scenery", $"{name}: {pieces.Count - before}");
    }

    // The map and the sublevels of the normal mode.
    List<string> Levels() {
        PropertyUtil.SearchPropertyInTemplate = true;
        game.ReadShaderMaps = true;
        var world = game.LoadPackageObject<UWorld>($"/Game/Maps/{code}/{code}.{code}");
        var levels = new List<string> { $"/Game/Maps/{code}/{code}" };
        foreach (var s in world.StreamingLevels ?? []) {
            var o = s.Load();
            if (o == null) continue;
            var c = o.GetOrDefault<FSoftObjectPath>("WorldAsset").AssetPathName.Text;
            if (o.ExportType == "LevelStreamingAlwaysLoaded" || AcceptedDynamics.Any(d => c.Split('.')[0].EndsWith(d)))
                levels.Add(c);
            else Log.Step("Sublevel of another mode, not read", c.Split('.')[0]);
        }
        return levels;
    }

    // What the game computed about the light of a level.
    List<UMapBuildDataRegistry> BuiltData(string level) {
        var bd = level.Split('.')[0] + "_BuiltData";
        if (!game.Files.ContainsKey("ShooterGame/Content" + bd["/Game".Length..] + ".uasset")) return [];
        try {
            return game.LoadPackage(bd).GetExports().OfType<UMapBuildDataRegistry>().ToList();
        } catch (Exception e) {
            Log.Step("FAILED to read the lighting", $"{bd}: {e.Message}");
            return [];
        }
    }

    bool skyOnly;

    // Only the sky and what is far away: clouds, islands and the sea. It is a map like the others, with nothing to touch.
    public void ConvertSky(string output) {
        skyOnly = true;
        ConvertAsset(output);
    }

    public void ConvertAsset(string output) {
        var levels = Levels();
        if (!skyOnly && game.Files.ContainsKey($"ShooterGame/Content/Maps/{code}/{code}_TeamSpawnPoints.umap"))
            ReadLevel($"/Game/Maps/{code}/{code}_TeamSpawnPoints", true);
        foreach (var n in levels)
            foreach (var r in BuiltData(n)) {
                foreach (var (g, d) in r.MeshBuildData ?? []) lights[g] = d;
                ReadAir(r);
            }
        Log.Step("Reading the map lighting", $"{lights.Count} registros");
        foreach (var n in levels)
            try { ReadLevel(n); } catch (Exception e) {
                Log.Step("FAILED to read the sublevel", $"{n}: {e.GetType().Name} {e.Message}");
                Ignore("failed sublevel");
            }
        Log.Step("Reading materials and textures", $"{materials.Count} materials");
        var reader = new Materials(game);
        var allReady = materials.ConvertAll(reader.Read);
        foreach (var (m, n) in reader.Notices) ignored[m] = n;
        var pieceLight = pieces.ConvertAll(p => reader.Tex(p.Light));
        Log.Step("Light textures",
            $"{pieceLight.Where(i => i >= 0).Distinct().Count()} textures at {pieceLight.Count(i => i >= 0)} pieces");
        var pieceShadow = pieces.ConvertAll(p => reader.Tex(p.Shadow));
        Log.Step("Contact shadows",
            $"{pieceShadow.Where(i => i >= 0).Distinct().Count()} textures at {pieceShadow.Count(i => i >= 0)} pieces");
        Save(output, reader.Textures, allReady, pieceLight, pieceShadow);
        if (!skyOnly) SaveAir(output);
        Log.Step("Surfaces", string.Join(", ", collisionSurface.GroupBy(q => q).OrderByDescending(q => q.Count())
            .Select(q => $"{q.Key}: {q.Count()}")));
        Log.Step("Collision and spawns",
            $"{collision.Count / 3} triangles, {playerOnly.Count / 3} for the player only, {bulletOnly.Count / 3} for bullets only, {fallZones.Count} fall zones, {spawnPoints.Count} spawn points ({string.Join(", ", spawnPoints.Select(i => i.Type).Distinct())}), {reader.Textures.Count} textures");
        foreach (var (m, n) in ignored) Log.Step("Left out", $"{m}: {n}");
        if (Environment.GetEnvironmentVariable("VAL_DEBUG") != null)
            foreach (var g in pieces.Where(p => p.Colors >= 0).SelectMany(p => p.Materials.Distinct().Select(m => (m, p)))
                .GroupBy(x => (allReady[x.m].Options, x.p.Colors != meshes[x.p.Mesh].Colors))) {
                var v = g.SelectMany(x => colors.Skip(x.p.Colors).Take(Math.Min(200, meshes[x.p.Mesh].Pos.Length))).Take(400000)
                    .ToArray();
                Console.WriteLine($"COLORS options={g.Key.Options} own={g.Key.Item2} pieces={g.Count()} " + string.Join(" ",
                    Enumerable.Range(0, 4).Select(c => {
                    var q = v.Select(x => (int)(x >> 8 * c & 255)).ToArray();
                    return $"{"RGBA"[c]} media={q.Average():0} zero={q.Count(z => z < 5) * 100 / q.Length}% full={q.Count(z => z > 250) * 100 / q.Length}%";
                })));
            }
        foreach (var q in parts) Log.Step("Part of the map", $"{q.Name}: {(q.Life > 0 ? q.Life : "never")} of life, {q.Faces.Count / 3} triangles");
        long tri = pieces.Sum(p => (long)meshes[p.Mesh].Idx.Length / 3);
        Log.Step("Map ready",
            $"{meshes.Count} meshes, {pieces.Count} pieces, {materials.Count} materials, {tri} triangles, {new FileInfo(output).Length / 1048576.0:0.0} MB in {output}");
    }

    public static void WriteMaterials(BinaryWriter w, List<Texture> textures, List<Material> allReady) {
        void Text(string s) {
            var b = Encoding.UTF8.GetBytes(s);
            w.Write(b.Length);
            w.Write(b);
        }
        w.Write(textures.Count);
        foreach (var t in textures) {
            w.Write((int)t.Format);
            w.Write(t.Srgb ? 1 : 0);
            w.Write(t.W);
            w.Write(t.H);
            w.Write(t.Mips.Length);
            foreach (var m in t.Mips) {
                w.Write(m.Length);
                w.Write(m);
            }
        }
        w.Write(allReady.Count);
        foreach (var m in allReady) {
            Text(m.Name);
            w.Write((int)m.Mode);
            w.Write(m.Color);
            w.Write(m.Normal);
            w.Write(m.Mra);
            w.Write(m.R);
            w.Write(m.G);
            w.Write(m.B);
            w.Write(m.Color2);
            w.Write(m.Normal2);
            w.Write(m.Mra2);
            w.Write(m.Options);
            w.Write(m.R2);
            w.Write(m.G2);
            w.Write(m.B2);
            w.Write(m.OnR);
            w.Write(m.OnG);
            w.Write(m.OnB);
            w.Write(m.Power);
            w.Write(m.Glow);
        }
    }

    // "TRMa"; sun; indirect light; fog; filtered reflection (128, 8 levels, 6 half precision RGBA faces); spawns; textures
    // (BC1/BC3/BC5 as in the game); materials; meshes (40-byte vertices, indices, sections); vertex colors; pieces (4x4 row
    // matrix, materials and the surface of each, colors and baked light); world collision triangles and the surface of each; the same for those that only
    // block the player and for those that only block bullets; fall zone boxes; the parts that move or break (Map.Parts).
    void Save(string output, List<Texture> textures, List<Material> allReady, List<int> pieceLight, List<int> pieceShadow) {
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        var tmp = output + ".parcial";
        using (var w = new BinaryWriter(new BufferedStream(File.Create(tmp), 1 << 20))) {
            void Text(string s) {
                var b = Encoding.UTF8.GetBytes(s);
                w.Write(b.Length);
                w.Write(b);
            }
            void V3(Vector3 v) {
                w.Write(v.X);
                w.Write(v.Y);
                w.Write(v.Z);
            }
            w.Write("TRMb"u8);
            V3(sun);
            V3(sunColor);
            V3(indirectLight);
            foreach (var q in fog) w.Write(q);
            w.Write(reflection?.Length ?? 0);
            foreach (var q in reflection ?? []) {
                w.Write(q.Length);
                foreach (var z in q) w.Write((Half)z);
            }
            w.Write(spawnPoints.Count);
            foreach (var i in spawnPoints) {
                V3(i.Pos);
                w.Write(i.Yaw);
            }
            WriteMaterials(w, textures, allReady);
            foreach (var m in allReady)
                foreach (var q in m.X) w.Write(q);
            w.Write(meshes.Count);
            foreach (var m in meshes) {
                Text(m.Name);
                w.Write(m.Pos.Length);
                w.Write(m.Idx.Length);
                w.Write(m.Sections.Length);
                for (var i = 0; i < m.Pos.Length; i++) {
                    V3(m.Pos[i]);
                    V3(m.Nor[i]);
                    w.Write(m.Uv[i].X);
                    w.Write(m.Uv[i].Y);
                    w.Write(m.LightUv[i].X);
                    w.Write(m.LightUv[i].Y);
                }
                foreach (var i in m.Idx) w.Write(i);
                foreach (var s in m.Sections) {
                    w.Write(s.Material);
                    w.Write(s.Start);
                    w.Write(s.Total);
                }
            }
            w.Write(colors.Count);
            foreach (var q in colors) w.Write(q);
            w.Write(pieces.Count);
            var np = 0;
            foreach (var p in pieces) {
                w.Write(p.Mesh);
                for (var l = 0; l < 4; l++)
                    for (var c = 0; c < 4; c++) w.Write(p.M[l, c]);
                w.Write(p.Materials.Length);
                foreach (var m in p.Materials) w.Write(m);
                w.Write(p.Surfaces);
                w.Write(p.Colors);
                w.Write(pieceLight[np]);
                w.Write(pieceShadow[np++]);
                foreach (var q in (Vector4[])[p.Uv, .. p.Dec]) {
                    w.Write(q.X);
                    w.Write(q.Y);
                    w.Write(q.Z);
                    w.Write(q.W);
                }
                w.Write(p.Detail);
            }
            foreach (var (l, p) in new[] { (collision, collisionSurface), (playerOnly, playerSurface),
                (bulletOnly, bulletSurface) }) {
                if (p.Count != l.Count / 3) throw new InvalidDataException("surfaces and triangles do not match");
                w.Write(l.Count / 3);
                foreach (var v in l) V3(v);
                w.Write(p.ToArray());
            }
            w.Write(fallZones.Count);
            foreach (var (a, b) in fallZones) {
                V3(a);
                V3(b);
            }
            SaveParts(w);
        }
        File.Move(tmp, output, true);
    }
}
