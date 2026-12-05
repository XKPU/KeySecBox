// SPDX-FileCopyrightText: 2026 K_PU
// SPDX-License-Identifier: AGPL-3.0-or-later
using System;
using System.IO;

namespace KeySecBox;

/// <summary>
/// 诊断日志：常规追踪仅在诊断模式下写入，失败详情不受开关限制。
/// </summary>
internal static class AppDiagnostics
{
    public static void Trace(string message)
    {
        if (!AppPaths.TraceEnabled) return;
        Write(message);
    }

    public static void TraceFailure(string message) => Write(message);

    private static void Write(string message)
    {
        try
        {
            Directory.CreateDirectory(AppPaths.DataDir);
            File.AppendAllText(AppPaths.TraceLog, $"[{DateTime.Now:HH:mm:ss.fff}] {message}\n");
        }
        catch { }
    }
}
