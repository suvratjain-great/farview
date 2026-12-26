// The block of black and white cells that the host's target window shows and the
// viewer's probe.js reads back out of the video: which variant is running, and
// what the host's processes used during the one before. probe.js holds the same
// layout; test/run.sh checks that the two agree.
// C# 5, because Windows PowerShell 5.1 compiles it.
using System;
using System.Collections.Generic;

namespace FarviewCompare
{
    public static class Code
    {
        public const int Columns = 13;
        public const int Rows = 6;
        public const int Magic = 0xA5;

        private static void Put(List<bool> bits, int value, int width)
        {
            int top = (1 << width) - 1;
            if (value < 0) value = 0;
            if (value > top) value = top;
            for (int i = width - 1; i >= 0; i--) bits.Add(((value >> i) & 1) != 0);
        }

        private static int Crc8(List<bool> bits)
        {
            int crc = 0;
            foreach (bool bit in bits)
            {
                crc ^= bit ? 0x80 : 0;
                crc = (crc & 0x80) != 0 ? ((crc << 1) ^ 0x07) & 0xFF : (crc << 1) & 0xFF;
            }
            return crc;
        }

        // phase: 0 settling, 1 measure now, 2 finished.
        // switchState: 0 nothing to confirm, 1 the host's log confirms the
        // switches, 2 the encoder refused one, 3 no confirmation seen.
        // The last* values are for the variant measured before.
        public static bool[] Encode(int variant, int phase, int round, int switchState, int lastValid,
                                    int lastVariant, int lastRound, int cpuTenths, int memoryMb,
                                    int gpuEncodePct, int gpu3dPct)
        {
            List<bool> bits = new List<bool>(Columns * Rows);
            Put(bits, Magic, 8);
            Put(bits, variant, 4);
            Put(bits, phase, 2);
            Put(bits, round, 3);
            Put(bits, switchState, 2);
            Put(bits, lastValid, 1);
            Put(bits, lastVariant, 4);
            Put(bits, lastRound, 3);
            Put(bits, cpuTenths, 12);
            Put(bits, memoryMb, 12);
            Put(bits, gpuEncodePct, 7);
            Put(bits, gpu3dPct, 7);
            Put(bits, Crc8(bits), 8);
            while (bits.Count < Columns * Rows) bits.Add(false);
            return bits.ToArray();
        }
    }
}
