// Opens the real target window (CompareTarget.cs), says how many clicks it has
// had whenever a line arrives on standard input, and closes on "quit".
using System;
using System.Threading;
using FarviewCompare;

internal static class Window
{
    private static int Main()
    {
        Target window = Target.Start();
        window.SetCode(Code.Encode(2, 1, 1, 1, 1, 0, 1, 123, 456, 7, 8));
        Console.WriteLine("open");
        string line;
        while ((line = Console.ReadLine()) != null && line != "quit")
            Console.WriteLine("clicks " + window.Clicks + " gone " + window.Gone);
        window.Shut();
        for (int i = 0; i < 100 && !window.Gone; i++) Thread.Sleep(50);
        Console.WriteLine("closed " + window.Gone);
        return window.Gone ? 0 : 1;
    }
}
