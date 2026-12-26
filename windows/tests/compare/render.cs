// Renders the target window's picture (CompareTarget.cs) to PNG files, with the
// values each one carries, for codec.py to decode with probe.js.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using FarviewCompare;

internal static class Render
{
    private static int Main(string[] args)
    {
        string directory = args[0];
        Random random = new Random(7);
        List<string> expected = new List<string>();
        int[][] sizes = { new[] { 1920, 1080 }, new[] { 1280, 720 }, new[] { 2560, 1440 }, new[] { 1366, 768 }, new[] { 2560, 1600 }, new[] { 960, 540 } };
        int number = 0;
        foreach (int[] size in sizes)
        {
            using (Bitmap noise = Scene.MakeNoise((int)(size[0] * 0.96), (int)(size[1] * (Scene.NoiseBottom - Scene.NoiseTop))))
            {
                for (int i = 0; i < 4; i++)
                {
                    int[] v =
                    {
                        random.Next(16), random.Next(3), random.Next(8), random.Next(4), random.Next(2), random.Next(16),
                        random.Next(8), random.Next(4096), random.Next(4096), random.Next(101), random.Next(101)
                    };
                    bool white = random.Next(2) == 1;
                    bool[] bits = Code.Encode(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10]);
                    string name = "frame" + number++ + ".png";
                    using (Bitmap picture = new Bitmap(size[0], size[1], PixelFormat.Format32bppArgb))
                    {
                        using (Graphics g = Graphics.FromImage(picture))
                            Scene.Draw(g, size[0], size[1], bits, white, noise, random.Next(5000));
                        picture.Save(Path.Combine(directory, name), ImageFormat.Png);
                    }
                    expected.Add(name + " " + (white ? 1 : 0) + " " + string.Join(",", Array.ConvertAll(v, x => x.ToString())));
                }
            }
        }
        File.WriteAllLines(Path.Combine(directory, "expected.txt"), expected.ToArray());
        return 0;
    }
}
