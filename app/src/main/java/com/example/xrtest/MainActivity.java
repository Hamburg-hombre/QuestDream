package com.example.xrtest;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

public class MainActivity extends Activity {
    private static final String TAG = "XRTEST";
    private static boolean libLoaded = false;

    static {
        Log.i(TAG, "static init: loading libxrtest");
        try {
            System.loadLibrary("xrtest");
            libLoaded = true;
            Log.i(TAG, "static init: loadLibrary OK");
        } catch (Throwable t) {
            Log.e(TAG, "static init: loadLibrary FAILED: " + t);
        }
    }

    private native String runTest(Activity activity);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Log.i(TAG, "onCreate reached, libLoaded=" + libLoaded);

        final TextView tv = new TextView(this);
        tv.setTextSize(18);
        tv.setPadding(40, 40, 40, 40);
        tv.setText("Running OpenXR test...");
        setContentView(tv);

        // Run on a background thread so a slow or blocked OpenXR call can't freeze onCreate.
        new Thread(() -> {
            String result;
            try {
                Log.i(TAG, "calling runTest");
                result = libLoaded ? runTest(MainActivity.this) : "libxrtest failed to load";
            } catch (Throwable t) {
                result = "Exception: " + t;
            }
            Log.i(TAG, "FINAL:\n" + result);
            final String shown = result;
            runOnUiThread(() -> tv.setText(shown));
        }, "xrtest-worker").start();
    }
}
