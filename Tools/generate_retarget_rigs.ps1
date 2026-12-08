# Writes Examples/Assets/Models/Retarget: two skinned test characters for animation retargeting (deterministic).
#   rig_a.gltf  plain names (Hips, Spine, Chest, UpperArm.L ...), metres, every bone's rest rotation identity, clip "Dance"
#   rig_b.gltf  Mixamo-style names (mixamorig:Hips, Spine / Spine1 / Spine2, LeftShoulder, LeftArm ... LeftToeBase), other
#               proportions (taller, longer legs), each bone's +Y along it (as Blender exports), under a Z-up root
#               "Armature" scaled 0.01 (centimetres, like many FBX files); no clips of its own
#   rig_b.clips.json  lists rig_a.gltf: its clips are retargeted onto rig B when it loads
param([string]$Out = "$PSScriptRoot/../Examples/Assets/Models/Retarget")
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $Out | Out-Null

Add-Type -Language CSharp @"
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

public static class RigGen {
    public struct V3 { public double X, Y, Z; public V3(double x, double y, double z) { X = x; Y = y; Z = z; }
        public static V3 operator -(V3 a, V3 b) { return new V3(a.X - b.X, a.Y - b.Y, a.Z - b.Z); }
        public static V3 operator +(V3 a, V3 b) { return new V3(a.X + b.X, a.Y + b.Y, a.Z + b.Z); }
        public static V3 operator *(V3 a, double s) { return new V3(a.X * s, a.Y * s, a.Z * s); }
        public double Len() { return Math.Sqrt(X * X + Y * Y + Z * Z); }
        public V3 Norm() { double l = Len(); return l > 1e-12 ? this * (1.0 / l) : new V3(0, 1, 0); } }
    public struct Q { public double X, Y, Z, W; public Q(double x, double y, double z, double w) { X = x; Y = y; Z = z; W = w; }
        public static Q Axis(V3 a, double ang) { a = a.Norm(); double s = Math.Sin(ang / 2); return new Q(a.X * s, a.Y * s, a.Z * s, Math.Cos(ang / 2)); }
        public static Q operator *(Q a, Q b) { return new Q(a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y, a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
            a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W, a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z); }
        public static Q FromTo(V3 a, V3 b) { a = a.Norm(); b = b.Norm(); double d = a.X * b.X + a.Y * b.Y + a.Z * b.Z;
            if (d > 0.999999) return new Q(0, 0, 0, 1);
            if (d < -0.999999) return Axis(Math.Abs(a.X) < 0.9 ? new V3(1, 0, 0) : new V3(0, 0, 1), Math.PI);
            V3 c = new V3(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);
            Q q = new Q(c.X, c.Y, c.Z, 1 + d); double l = Math.Sqrt(q.X * q.X + q.Y * q.Y + q.Z * q.Z + q.W * q.W); return new Q(q.X / l, q.Y / l, q.Z / l, q.W / l); } }
    // column-major 4x4 (glTF order)
    public static double[] Mat(V3 t, Q q, double s) {
        double x = q.X, y = q.Y, z = q.Z, w = q.W;
        return new double[] {
            (1 - 2 * (y * y + z * z)) * s, (2 * (x * y + z * w)) * s, (2 * (x * z - y * w)) * s, 0,
            (2 * (x * y - z * w)) * s, (1 - 2 * (x * x + z * z)) * s, (2 * (y * z + x * w)) * s, 0,
            (2 * (x * z + y * w)) * s, (2 * (y * z - x * w)) * s, (1 - 2 * (x * x + y * y)) * s, 0,
            t.X, t.Y, t.Z, 1 };
    }
    public static double[] Mul(double[] a, double[] b) { var r = new double[16];
        for (int c = 0; c < 4; c++) for (int rr = 0; rr < 4; rr++) { double v = 0; for (int k = 0; k < 4; k++) v += a[k * 4 + rr] * b[c * 4 + k]; r[c * 4 + rr] = v; } return r; }
    public static double[] Inv(double[] m) {   // affine: rotation-scale part inverted by its cofactors
        double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
        double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
        double[] r3 = { (e * i - f * h) / det, -(b * i - c * h) / det, (b * f - c * e) / det,
                        -(d * i - f * g) / det, (a * i - c * g) / det, -(a * f - c * d) / det,
                        (d * h - e * g) / det, -(a * h - b * g) / det, (a * e - b * d) / det };   // row-major inverse
        var r = new double[16];
        r[0] = r3[0]; r[4] = r3[1]; r[8] = r3[2]; r[1] = r3[3]; r[5] = r3[4]; r[9] = r3[5]; r[2] = r3[6]; r[6] = r3[7]; r[10] = r3[8];
        r[12] = -(r[0] * m[12] + r[4] * m[13] + r[8] * m[14]); r[13] = -(r[1] * m[12] + r[5] * m[13] + r[9] * m[14]); r[14] = -(r[2] * m[12] + r[6] * m[13] + r[10] * m[14]);
        r[15] = 1; return r; }
    public static void Decompose(double[] m, out V3 t, out Q q, out double s) {
        t = new V3(m[12], m[13], m[14]);
        s = Math.Sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        double m00 = m[0] / s, m11 = m[5] / s, m22 = m[10] / s, m21 = m[6] / s, m12 = m[9] / s, m02 = m[8] / s, m20 = m[2] / s, m10 = m[1] / s, m01 = m[4] / s;
        double tr = m00 + m11 + m22;
        if (tr > 0) { double S = Math.Sqrt(tr + 1) * 2; q = new Q((m21 - m12) / S, (m02 - m20) / S, (m10 - m01) / S, 0.25 * S); }
        else if (m00 > m11 && m00 > m22) { double S = Math.Sqrt(1 + m00 - m11 - m22) * 2; q = new Q(0.25 * S, (m01 + m10) / S, (m02 + m20) / S, (m21 - m12) / S); }
        else if (m11 > m22) { double S = Math.Sqrt(1 + m11 - m00 - m22) * 2; q = new Q((m01 + m10) / S, 0.25 * S, (m12 + m21) / S, (m02 - m20) / S); }
        else { double S = Math.Sqrt(1 + m22 - m00 - m11) * 2; q = new Q((m02 + m20) / S, (m12 + m21) / S, 0.25 * S, (m10 - m01) / S); }
    }

    static string F(double v) { return ((float)v).ToString("R", CultureInfo.InvariantCulture); }

    public class Bone { public string Name; public int Parent; public V3 Pos; public double[] Global; public double[] Local; }

    // Writes one rig. rootQ / rootScale: an extra root node "Armature" above the bones (identity / 1: none)
    public static void Write(string dir, string stem, List<Bone> bones, bool yAlong, Q rootQ, double rootScale, bool withClip) {
        bool hasRoot = rootScale != 1.0 || rootQ.W < 0.99999;
        double[] root = Mat(new V3(0, 0, 0), rootQ, rootScale);
        // rest orientations: identity, or +Y towards the first child (leaves: the parent's)
        for (int i = 0; i < bones.Count; i++) {
            Q q = new Q(0, 0, 0, 1);
            if (yAlong) {
                int child = -1; for (int j = 0; j < bones.Count; j++) if (bones[j].Parent == i) { child = j; break; }
                if (child >= 0) q = Q.FromTo(new V3(0, 1, 0), bones[child].Pos - bones[i].Pos);
                else if (bones[i].Parent >= 0) { V3 tt; double ss; Decompose(bones[bones[i].Parent].Global, out tt, out q, out ss); }
            }
            bones[i].Global = Mat(bones[i].Pos, q, hasRoot ? rootScale : 1.0);   // (bones live in the root's units)
        }
        for (int i = 0; i < bones.Count; i++) {
            double[] parent = bones[i].Parent >= 0 ? bones[bones[i].Parent].Global : (hasRoot ? root : null);
            bones[i].Local = parent == null ? bones[i].Global : Mul(Inv(parent), bones[i].Global);
        }

        var bin = new MemoryStream(); var bw = new BinaryWriter(bin);
        var views = new List<string>(); var accs = new List<string>();
        Func<int> align = () => { while (bin.Length % 4 != 0) bw.Write((byte)0); return (int)bin.Length; };
        Func<int, int, string, int, string, int> addAcc = (off, count, type, comp, extra) => {
            views.Add(string.Format("{{\"buffer\":0,\"byteOffset\":{0},\"byteLength\":{1}}}", off, (int)bin.Length - off));
            accs.Add(string.Format("{{\"bufferView\":{0},\"componentType\":{1},\"count\":{2},\"type\":\"{3}\"{4}}}", views.Count - 1, comp, count, type, extra));
            return accs.Count - 1; };

        // ---- the mesh: a box along each bone, wholly weighted to it
        var pos = new List<V3>(); var nrm = new List<V3>(); var joint = new List<int>(); var idx = new List<int>();
        for (int i = 0; i < bones.Count; i++) {
            int child = -1; for (int j = 0; j < bones.Count; j++) if (bones[j].Parent == i) { child = j; break; }
            V3 a = bones[i].Pos, b = child >= 0 ? bones[child].Pos : a + new V3(0, 0.06, 0);
            V3 d = (b - a); double len = d.Len(); V3 ax = d.Norm();
            V3 up = Math.Abs(ax.Y) > 0.9 ? new V3(1, 0, 0) : new V3(0, 1, 0);
            V3 s1 = new V3(ax.Y * up.Z - ax.Z * up.Y, ax.Z * up.X - ax.X * up.Z, ax.X * up.Y - ax.Y * up.X).Norm();
            V3 s2 = new V3(ax.Y * s1.Z - ax.Z * s1.Y, ax.Z * s1.X - ax.X * s1.Z, ax.X * s1.Y - ax.Y * s1.X).Norm();
            double w = 0.03;
            V3[] c = new V3[8];
            for (int k = 0; k < 8; k++) c[k] = a + ax * ((k & 4) != 0 ? len * 0.92 : len * 0.08) + s1 * ((k & 1) != 0 ? w : -w) + s2 * ((k & 2) != 0 ? w : -w);
            int[][] faces = { new[] { 0, 2, 3, 1 }, new[] { 4, 5, 7, 6 }, new[] { 0, 1, 5, 4 }, new[] { 2, 6, 7, 3 }, new[] { 0, 4, 6, 2 }, new[] { 1, 3, 7, 5 } };
            foreach (var f in faces) {
                V3 e1 = c[f[1]] - c[f[0]], e2 = c[f[2]] - c[f[0]];
                V3 n = new V3(e1.Y * e2.Z - e1.Z * e2.Y, e1.Z * e2.X - e1.X * e2.Z, e1.X * e2.Y - e1.Y * e2.X).Norm();
                V3 center = (c[0] + c[7]) * 0.5; V3 fc = (c[f[0]] + c[f[2]]) * 0.5;
                bool flip = ((fc - center).X * n.X + (fc - center).Y * n.Y + (fc - center).Z * n.Z) < 0;
                int bi = pos.Count;
                for (int k = 0; k < 4; k++) { pos.Add(c[f[k]]); nrm.Add(flip ? n * -1 : n); joint.Add(i); }
                if (flip) idx.AddRange(new[] { bi, bi + 2, bi + 1, bi, bi + 3, bi + 2 }); else idx.AddRange(new[] { bi, bi + 1, bi + 2, bi, bi + 2, bi + 3 });
            }
        }
        double[] mn = { 1e9, 1e9, 1e9 }, mx = { -1e9, -1e9, -1e9 };
        int o = align(); foreach (var p in pos) { bw.Write((float)p.X); bw.Write((float)p.Y); bw.Write((float)p.Z);
            mn[0] = Math.Min(mn[0], p.X); mn[1] = Math.Min(mn[1], p.Y); mn[2] = Math.Min(mn[2], p.Z); mx[0] = Math.Max(mx[0], p.X); mx[1] = Math.Max(mx[1], p.Y); mx[2] = Math.Max(mx[2], p.Z); }
        int aPos = addAcc(o, pos.Count, "VEC3", 5126, string.Format(",\"min\":[{0},{1},{2}],\"max\":[{3},{4},{5}]", F(mn[0]), F(mn[1]), F(mn[2]), F(mx[0]), F(mx[1]), F(mx[2])));
        o = align(); foreach (var n in nrm) { bw.Write((float)n.X); bw.Write((float)n.Y); bw.Write((float)n.Z); }
        int aNrm = addAcc(o, nrm.Count, "VEC3", 5126, "");
        o = align(); foreach (var j in joint) { bw.Write((byte)j); bw.Write((byte)0); bw.Write((byte)0); bw.Write((byte)0); }
        int aJnt = addAcc(o, joint.Count, "VEC4", 5121, "");
        o = align(); foreach (var j in joint) { bw.Write(1f); bw.Write(0f); bw.Write(0f); bw.Write(0f); }
        int aWgt = addAcc(o, joint.Count, "VEC4", 5126, "");
        o = align(); foreach (var i in idx) bw.Write((uint)i);
        int aIdx = addAcc(o, idx.Count, "SCALAR", 5125, "");
        o = align(); foreach (var b in bones) { double[] ib = Inv(b.Global); foreach (var v in ib) bw.Write((float)v); }
        int aIbm = addAcc(o, bones.Count, "MAT4", 5126, "");

        // ---- nodes: [Armature], bones..., the mesh
        int first = hasRoot ? 1 : 0;
        var nodes = new List<string>();
        if (hasRoot) nodes.Add(string.Format("{{\"name\":\"Armature\",\"rotation\":[{0},{1},{2},{3}],\"scale\":[{4},{4},{4}],\"children\":[{5}]}}",
            F(rootQ.X), F(rootQ.Y), F(rootQ.Z), F(rootQ.W), F(rootScale), first));
        for (int i = 0; i < bones.Count; i++) {
            V3 t; Q q; double s; Decompose(bones[i].Local, out t, out q, out s);
            var kids = new List<string>(); for (int j = 0; j < bones.Count; j++) if (bones[j].Parent == i) kids.Add((j + first).ToString());
            nodes.Add(string.Format("{{\"name\":\"{0}\",\"translation\":[{1},{2},{3}],\"rotation\":[{4},{5},{6},{7}]{8}}}", bones[i].Name,
                F(t.X), F(t.Y), F(t.Z), F(q.X), F(q.Y), F(q.Z), F(q.W), kids.Count > 0 ? ",\"children\":[" + string.Join(",", kids) + "]" : ""));
        }
        int meshNode = nodes.Count;
        nodes.Add(string.Format("{{\"name\":\"{0}_Body\",\"mesh\":0,\"skin\":0}}", stem));
        var joints = new List<string>(); for (int i = 0; i < bones.Count; i++) joints.Add((i + first).ToString());

        // ---- the clip (rig A): sampled every 0.125 s for 2 s
        string anims = "";
        if (withClip) {
            int keys = 17; var times = new double[keys]; for (int k = 0; k < keys; k++) times[k] = k * 0.125;
            o = align(); foreach (var t in times) bw.Write((float)t);
            int aTime = addAcc(o, keys, "SCALAR", 5126, ",\"min\":[0],\"max\":[2]");
            var channels = new List<string>(); var samplers = new List<string>();
            Action<string, Func<double, Q>> rot = (name, f) => {
                int bi = bones.FindIndex(b => b.Name == name);
                o = align(); foreach (var t in times) { Q q = f(t); bw.Write((float)q.X); bw.Write((float)q.Y); bw.Write((float)q.Z); bw.Write((float)q.W); }
                int acc = addAcc(o, keys, "VEC4", 5126, "");
                samplers.Add(string.Format("{{\"input\":{0},\"output\":{1},\"interpolation\":\"LINEAR\"}}", aTime, acc));
                channels.Add(string.Format("{{\"sampler\":{0},\"target\":{{\"node\":{1},\"path\":\"rotation\"}}}}", samplers.Count - 1, bi + first)); };
            double P = Math.PI;
            { int bi = bones.FindIndex(b => b.Name == "Hips");
              o = align(); foreach (var t in times) { V3 p = bones[bi].Pos + new V3(0.05 * Math.Sin(P * t), 0.06 * Math.Sin(2 * P * t), 0); bw.Write((float)p.X); bw.Write((float)p.Y); bw.Write((float)p.Z); }
              int acc = addAcc(o, keys, "VEC3", 5126, "");
              samplers.Add(string.Format("{{\"input\":{0},\"output\":{1},\"interpolation\":\"LINEAR\"}}", aTime, acc));
              channels.Add(string.Format("{{\"sampler\":{0},\"target\":{{\"node\":{1},\"path\":\"translation\"}}}}", samplers.Count - 1, bi + first)); }
            rot("Spine", t => Q.Axis(new V3(0, 1, 0), 0.35 * Math.Sin(P * t)));
            rot("Chest", t => Q.Axis(new V3(1, 0, 0), 0.2 * Math.Sin(2 * P * t)));
            rot("Head", t => Q.Axis(new V3(1, 0, 0), 0.3 * Math.Sin(2 * P * t)));
            rot("UpperArm.L", t => Q.Axis(new V3(0, 0, 1), 0.9 * Math.Sin(P * t)));
            rot("Forearm.L", t => Q.Axis(new V3(0, 1, 0), -1.0 * (0.5 - 0.5 * Math.Cos(2 * P * t))));
            rot("UpperArm.R", t => Q.Axis(new V3(1, 0, 0), 0.7 * Math.Sin(2 * P * t)) * Q.Axis(new V3(0, 0, 1), -0.4));
            rot("Thigh.L", t => Q.Axis(new V3(1, 0, 0), -0.6 * Math.Sin(2 * P * t)));
            rot("Shin.L", t => Q.Axis(new V3(1, 0, 0), 0.8 * (0.5 + 0.5 * Math.Sin(2 * P * t))));
            rot("Thigh.R", t => Q.Axis(new V3(1, 0, 0), 0.6 * Math.Sin(2 * P * t)));
            anims = ",\"animations\":[{\"name\":\"Dance\",\"channels\":[" + string.Join(",", channels) + "],\"samplers\":[" + string.Join(",", samplers) + "]}]";
        }
        bw.Flush();
        byte[] data = bin.ToArray();
        File.WriteAllBytes(Path.Combine(dir, stem + ".bin"), data);
        var sb = new StringBuilder();
        sb.Append("{\"asset\":{\"version\":\"2.0\",\"generator\":\"MDB Engine Tools/generate_retarget_rigs.ps1\"},\"scene\":0,");
        sb.AppendFormat("\"scenes\":[{{\"nodes\":[0,{0}]}}],", meshNode);
        sb.Append("\"nodes\":[\n  " + string.Join(",\n  ", nodes) + "],\n");
        sb.AppendFormat("\"skins\":[{{\"joints\":[{0}],\"inverseBindMatrices\":{1},\"skeleton\":{2}}}],\n", string.Join(",", joints), aIbm, first);
        sb.AppendFormat("\"meshes\":[{{\"name\":\"{0}\",\"primitives\":[{{\"attributes\":{{\"POSITION\":{1},\"NORMAL\":{2},\"JOINTS_0\":{3},\"WEIGHTS_0\":{4}}},\"indices\":{5},\"material\":0}}]}}],\n",
            stem, aPos, aNrm, aJnt, aWgt, aIdx);
        sb.Append("\"materials\":[{\"name\":\"Rig\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.7,0.72,0.75,1],\"metallicFactor\":0,\"roughnessFactor\":0.6}}]");
        sb.Append(anims);
        sb.AppendFormat(",\n\"buffers\":[{{\"uri\":\"{0}.bin\",\"byteLength\":{1}}}],\n", stem, data.Length);
        sb.Append("\"bufferViews\":[\n  " + string.Join(",\n  ", views) + "],\n");
        sb.Append("\"accessors\":[\n  " + string.Join(",\n  ", accs) + "]}\n");
        File.WriteAllText(Path.Combine(dir, stem + ".gltf"), sb.ToString(), new UTF8Encoding(false));
    }

    public static Bone B(string name, int parent, double x, double y, double z) { return new Bone { Name = name, Parent = parent, Pos = new V3(x, y, z) }; }
}
"@

# ---- rig A: plain names, metres, identity rotations; its left is +X (it faces +Z)
$a = New-Object 'System.Collections.Generic.List[RigGen+Bone]'
$a.Add([RigGen]::B("Hips", -1, 0, 1.0, 0))
$a.Add([RigGen]::B("Spine", 0, 0, 1.15, 0))
$a.Add([RigGen]::B("Chest", 1, 0, 1.35, 0))
$a.Add([RigGen]::B("Neck", 2, 0, 1.55, 0))
$a.Add([RigGen]::B("Head", 3, 0, 1.65, 0))
$a.Add([RigGen]::B("UpperArm.L", 2, 0.2, 1.5, 0))
$a.Add([RigGen]::B("Forearm.L", 5, 0.48, 1.5, 0))
$a.Add([RigGen]::B("Hand.L", 6, 0.74, 1.5, 0))
$a.Add([RigGen]::B("UpperArm.R", 2, -0.2, 1.5, 0))
$a.Add([RigGen]::B("Forearm.R", 8, -0.48, 1.5, 0))
$a.Add([RigGen]::B("Hand.R", 9, -0.74, 1.5, 0))
$a.Add([RigGen]::B("Thigh.L", 0, 0.1, 0.95, 0))
$a.Add([RigGen]::B("Shin.L", 11, 0.1, 0.52, 0))
$a.Add([RigGen]::B("Foot.L", 12, 0.1, 0.08, 0))
$a.Add([RigGen]::B("Thigh.R", 0, -0.1, 0.95, 0))
$a.Add([RigGen]::B("Shin.R", 14, -0.1, 0.52, 0))
$a.Add([RigGen]::B("Foot.R", 15, -0.1, 0.08, 0))
[RigGen]::Write($Out, "rig_a", $a, $false, (New-Object RigGen+Q(0, 0, 0, 1)), 1.0, $true)

# ---- rig B: Mixamo names, taller with longer legs, bones along +Y, under a Z-up root in centimetres
$b = New-Object 'System.Collections.Generic.List[RigGen+Bone]'
$b.Add([RigGen]::B("mixamorig:Hips", -1, 0, 1.1, 0))
$b.Add([RigGen]::B("mixamorig:Spine", 0, 0, 1.22, 0))
$b.Add([RigGen]::B("mixamorig:Spine1", 1, 0, 1.36, 0))
$b.Add([RigGen]::B("mixamorig:Spine2", 2, 0, 1.5, 0.01))
$b.Add([RigGen]::B("mixamorig:Neck", 3, 0, 1.68, 0.01))
$b.Add([RigGen]::B("mixamorig:Head", 4, 0, 1.8, 0.02))
$b.Add([RigGen]::B("mixamorig:LeftShoulder", 3, 0.06, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:LeftArm", 6, 0.2, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:LeftForeArm", 7, 0.5, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:LeftHand", 8, 0.78, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:RightShoulder", 3, -0.06, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:RightArm", 10, -0.2, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:RightForeArm", 11, -0.5, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:RightHand", 12, -0.78, 1.62, 0))
$b.Add([RigGen]::B("mixamorig:LeftUpLeg", 0, 0.11, 1.05, 0))
$b.Add([RigGen]::B("mixamorig:LeftLeg", 14, 0.11, 0.58, 0.01))
$b.Add([RigGen]::B("mixamorig:LeftFoot", 15, 0.11, 0.09, 0))
$b.Add([RigGen]::B("mixamorig:LeftToeBase", 16, 0.11, 0.02, 0.12))
$b.Add([RigGen]::B("mixamorig:RightUpLeg", 0, -0.11, 1.05, 0))
$b.Add([RigGen]::B("mixamorig:RightLeg", 18, -0.11, 0.58, 0.01))
$b.Add([RigGen]::B("mixamorig:RightFoot", 19, -0.11, 0.09, 0))
$b.Add([RigGen]::B("mixamorig:RightToeBase", 20, -0.11, 0.02, 0.12))
$rootQ = [RigGen+Q]::Axis((New-Object RigGen+V3(1, 0, 0)), -[Math]::PI / 2)
[RigGen]::Write($Out, "rig_b", $b, $true, $rootQ, 0.01, $false)

'{ "clips": [ "Models/Retarget/rig_a.gltf" ] }' | Set-Content -NoNewline -Encoding ascii (Join-Path $Out "rig_b.clips.json")
Write-Host "Wrote rig_a.gltf ($($a.Count) bones, clip Dance), rig_b.gltf ($($b.Count) bones) and rig_b.clips.json"
