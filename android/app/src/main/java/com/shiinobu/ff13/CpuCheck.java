package com.shiinobu.ff13;

import java.io.BufferedReader;
import java.io.FileReader;
import java.io.IOException;

/**
 * The normal APK is compiled for ARMv8.2. Phones with only Cortex-A53/A57/A72/A73 cores (ARMv8.0) stop with
 * SIGILL at the first atomic instruction, so the launcher has to say so before any native code runs.
 * The ARMv8.0 APK runs on every phone, but newer CPUs are faster with the normal one.
 */
final class CpuCheck {
    private static final String BASELINE_V80 = "armv8-a";
    private static Boolean supported;

    private CpuCheck() {}

    static synchronized boolean isSupported() {
        if (supported == null) {
            supported = BASELINE_V80.equals(BuildConfig.CPU_BASELINE) || hasAtomics(readFeatures());
        }
        return supported;
    }

    /** True when this is the ARMv8.0 APK on a phone that can run the normal one. */
    static boolean canUseNormalApk() {
        return canUseNormalApk(BuildConfig.CPU_BASELINE, readFeatures());
    }

    /** Unlike the check above, an unreadable list gives no advice: the normal APK might not start. */
    static boolean canUseNormalApk(String baseline, String features) {
        return BASELINE_V80.equals(baseline) && features != null && hasAtomics(features);
    }

    /** ARMv8.1 introduced the "atomics" feature. An unreadable list does not block anyone. */
    static boolean hasAtomics(String features) {
        return features == null || (" " + features.trim() + " ").contains(" atomics ");
    }

    private static String readFeatures() {
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
            String line;
            while ((line = r.readLine()) != null) {
                int colon = line.indexOf(':');
                if (colon > 0 && line.substring(0, colon).trim().equals("Features")) return line.substring(colon + 1);
            }
        } catch (IOException ignored) {}
        return null;
    }
}
