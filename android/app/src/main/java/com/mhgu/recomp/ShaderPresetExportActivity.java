package com.mhgu.recomp;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.util.Log;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/** Exports the selected ReShade preset INI through Android's Storage Access Framework. */
public final class ShaderPresetExportActivity extends Activity {
    private static final String TAG = "MHGU";
    private static final int CREATE_PRESET = 1;
    private static final long MAX_PRESET_BYTES = 4L << 20;

    private File source;
    private static native void nativeShaderPresetExportDiagnostic(String message);

    private void detail(String message) {
        try {
            nativeShaderPresetExportDiagnostic(message == null ? "" : message);
        } catch (UnsatisfiedLinkError e) {
            Log.i(TAG, "DetailedLog preset export diagnostic unavailable: " + message);
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            AppHome.ensure(this);
            source = selectedPresetFile();
            detail("begin source=" + source.getCanonicalPath() + " bytes=" + source.length());

            Intent pick = new Intent(Intent.ACTION_CREATE_DOCUMENT);
            pick.addCategory(Intent.CATEGORY_OPENABLE);
            pick.setType("text/plain");
            pick.putExtra(Intent.EXTRA_TITLE, source.getName());
            startActivityForResult(pick, CREATE_PRESET);
        } catch (ActivityNotFoundException e) {
            fail("No Android document save picker is available.", e);
        } catch (Exception e) {
            fail("Cannot prepare the selected ReShade preset: " + message(e), e);
        }
    }

    private File selectedPresetFile() throws Exception {
        File shaderRoot = new File(AppHome.home(this), "shaders");
        String relative = readMarker(new File(shaderRoot, "active_preset.txt"));
        validateRelativePreset(relative);

        File presetRoot = new File(shaderRoot, "presets").getCanonicalFile();
        if (!presetRoot.isDirectory()) throw new IOException("The ReShade presets folder does not exist.");

        File selected = new File(presetRoot, relative).getCanonicalFile();
        String prefix = presetRoot.getPath() + File.separator;
        if (!selected.getPath().startsWith(prefix))
            throw new IOException("The selected preset path is outside the presets folder.");
        if (!selected.isFile()) throw new IOException("The selected preset INI is missing.");

        long size = selected.length();
        if (size <= 0 || size > MAX_PRESET_BYTES)
            throw new IOException("The selected preset is empty or exceeds the 4 MiB export limit.");
        return selected;
    }

    private static String readMarker(File marker) throws IOException {
        if (!marker.isFile()) throw new IOException("No ReShade preset is selected.");
        try (FileInputStream in = new FileInputStream(marker);
             ByteArrayOutputStream bytes = new ByteArrayOutputStream()) {
            byte[] buffer = new byte[256];
            for (int n; (n = in.read(buffer)) != -1; ) {
                if (n == 0) continue;
                if (bytes.size() + n > 1024)
                    throw new IOException("The selected preset marker is too large.");
                bytes.write(buffer, 0, n);
            }
            return new String(bytes.toByteArray(), StandardCharsets.UTF_8).trim();
        }
    }

    private static void validateRelativePreset(String name) throws IOException {
        if (name == null || name.isEmpty() || name.length() > 480 ||
                name.startsWith("/") || name.startsWith("\\") || name.indexOf(':') >= 0)
            throw new IOException("The selected preset name is invalid.");

        String portable = name.replace('\\', '/');
        String[] parts = portable.split("/", -1);
        for (String part : parts) {
            if (part.isEmpty() || ".".equals(part) || "..".equals(part))
                throw new IOException("The selected preset path is invalid.");
            for (int i = 0; i < part.length(); i++) {
                char c = part.charAt(i);
                if (c < 0x20 || c == 0x7f)
                    throw new IOException("The selected preset path contains a control character.");
            }
        }
        String leaf = parts[parts.length - 1].toLowerCase(Locale.ROOT);
        if (!leaf.endsWith(".ini"))
            throw new IOException("The selected file is not a ReShade .ini preset.");
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != CREATE_PRESET) return;
        if (result != RESULT_OK || data == null || data.getData() == null) {
            detail("cancelled by user");
            finish();
            return;
        }

        Uri destination = data.getData();
        try {
            long expected = source.length();
            long copied = 0;
            try (FileInputStream in = new FileInputStream(source);
                 OutputStream out = getContentResolver().openOutputStream(destination, "w")) {
                if (out == null)
                    throw new IOException("The selected document provider cannot write this file.");
                byte[] buffer = new byte[32 * 1024];
                for (int n; (n = in.read(buffer)) != -1; ) {
                    if (n == 0) continue;
                    copied += n;
                    if (copied > MAX_PRESET_BYTES)
                        throw new IOException("The preset grew beyond the 4 MiB export limit.");
                    out.write(buffer, 0, n);
                }
                out.flush();
            }
            if (copied != expected || source.length() != expected)
                throw new IOException("Preset size changed during export; the copy may be incomplete.");

            String message = "ReShade preset exported: " + source.getName() + " (" + copied + " bytes)";
            detail("success destination=" + destination + " bytes=" + copied + " source=" + source.getName());
            Log.i(TAG, message);
            Toast.makeText(this, message, Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            try {
                DocumentsContract.deleteDocument(getContentResolver(), destination);
            } catch (Exception ignored) {
                // Some document providers do not allow deleting a partially written destination.
            }
            fail("Preset export failed: " + message(e), e);
        } finally {
            finish();
        }
    }

    private void fail(String text, Exception error) {
        Log.e(TAG, "ReShade preset export: " + text, error);
        detail("failed reason=" + text);
        Toast.makeText(this, text, Toast.LENGTH_LONG).show();
        finish();
    }

    private static String message(Exception e) {
        String value = e.getMessage();
        return value == null || value.trim().isEmpty() ? e.getClass().getSimpleName() : value;
    }
}
