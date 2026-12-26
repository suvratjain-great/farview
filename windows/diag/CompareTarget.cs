// The host's side of the comparison: a full-screen window that the viewer
// streams. It shows the code block (CompareCode.cs), a block that changes
// between black and white on every click, which is what the viewer times, and a
// strip of moving noise so that the encoder has real work, as with video or a
// game. It runs its own thread, so a click is answered whatever the script is
// doing. Esc closes it and ends the run.
// C# 5, because Windows PowerShell 5.1 compiles it.
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace FarviewCompare
{
    // Where things are, as fractions of the screen. probe.js holds the same numbers.
    public static class Scene
    {
        public const double CodeLeft = 0.02, CodeTop = 0.04, CellWidth = 0.033, CellHeight = 0.055;
        public const double FlipLeft = 0.56, FlipTop = 0.05, FlipRight = 0.98, FlipBottom = 0.60;
        public const double NoiseTop = 0.64, NoiseBottom = 0.97;

        public static Bitmap MakeNoise(int width, int height)
        {
            Random random = new Random(1);
            Bitmap small = new Bitmap(Math.Max(1, width / 8), Math.Max(1, height / 8), PixelFormat.Format32bppArgb);
            for (int y = 0; y < small.Height; y++)
                for (int x = 0; x < small.Width; x++)
                {
                    int v = random.Next(40, 216);
                    small.SetPixel(x, y, Color.FromArgb(v, random.Next(40, 216), v));
                }
            Bitmap noise = new Bitmap(width, height, PixelFormat.Format32bppPArgb);
            using (Graphics g = Graphics.FromImage(noise))
            {
                g.InterpolationMode = InterpolationMode.NearestNeighbor;
                g.PixelOffsetMode = PixelOffsetMode.Half;
                g.DrawImage(small, new Rectangle(0, 0, width, height));
            }
            small.Dispose();
            return noise;
        }

        private static Rectangle Area(int width, int height, double left, double top, double right, double bottom)
        {
            return Rectangle.FromLTRB((int)(width * left), (int)(height * top), (int)(width * right), (int)(height * bottom));
        }

        public static void Draw(Graphics g, int width, int height, bool[] bits, bool white, Bitmap noise, int offset)
        {
            g.Clear(Color.FromArgb(96, 96, 96));
            if (noise != null && noise.Width > 0)
            {
                Rectangle strip = Area(width, height, 0.02, NoiseTop, 0.98, NoiseBottom);
                g.SetClip(strip);
                int shift = offset % noise.Width;
                g.DrawImageUnscaled(noise, strip.Left - shift, strip.Top);
                g.DrawImageUnscaled(noise, strip.Left - shift + noise.Width, strip.Top);
                g.ResetClip();
            }
            g.FillRectangle(white ? Brushes.White : Brushes.Black,
                            Area(width, height, FlipLeft, FlipTop, FlipRight, FlipBottom));
            if (bits == null) return;
            for (int i = 0; i < bits.Length; i++)
            {
                int column = i % Code.Columns, row = i / Code.Columns;
                double left = CodeLeft + column * CellWidth, top = CodeTop + row * CellHeight;
                g.FillRectangle(bits[i] ? Brushes.White : Brushes.Black,
                                Area(width, height, left, top, left + CellWidth, top + CellHeight));
            }
        }
    }

    public sealed class Target : Form
    {
        private volatile bool[] bits;
        private volatile bool closedByUser;
        private bool white;
        private int clicks;
        private int offset;
        private Bitmap noise;
        private readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();

        [DllImport("user32.dll")]
        private static extern bool SetProcessDPIAware();

        private Target()
        {
            Text = "Farview comparison target (Esc ends the run)";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            Bounds = Screen.PrimaryScreen.Bounds;
            TopMost = true;
            KeyPreview = true;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer, true);
            noise = Scene.MakeNoise((int)(Bounds.Width * 0.96), (int)(Bounds.Height * (Scene.NoiseBottom - Scene.NoiseTop)));
            timer.Interval = 15;
            timer.Tick += delegate { offset += 7; Invalidate(); };
            timer.Start();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Scene.Draw(e.Graphics, ClientSize.Width, ClientSize.Height, bits, white, noise, offset);
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            white = !white;
            Interlocked.Increment(ref clicks);
            Invalidate();
            Update();
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.KeyCode == Keys.Escape) Close();
        }

        protected override void OnFormClosed(FormClosedEventArgs e)
        {
            closedByUser = true;
            timer.Stop();
            base.OnFormClosed(e);
        }

        public void SetCode(bool[] value) { bits = value; }
        public bool Gone { get { return closedByUser; } }
        public int Clicks { get { return Thread.VolatileRead(ref clicks); } }

        public void Shut()
        {
            if (!closedByUser && IsHandleCreated) BeginInvoke(new MethodInvoker(Close));
        }

        public static Target Start()
        {
            // Without it, a scaled display gives a small, blurred window.
            try { SetProcessDPIAware(); }
            catch (EntryPointNotFoundException) { }
            catch (DllNotFoundException) { }
            Target window = null;
            Exception failure = null;
            ManualResetEvent ready = new ManualResetEvent(false);
            Thread thread = new Thread(delegate()
            {
                try
                {
                    window = new Target();
                    window.Shown += delegate { window.Activate(); ready.Set(); };
                    Application.Run(window);
                }
                catch (Exception e) { failure = e; }
                finally { ready.Set(); }
            });
            thread.SetApartmentState(ApartmentState.STA);
            thread.IsBackground = true;
            thread.Start();
            ready.WaitOne(15000);
            if (failure != null) throw new InvalidOperationException("The target window failed.", failure);
            return window;
        }
    }
}
