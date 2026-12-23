// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

package dev.openrac.launcher;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ResultReceiver;

import java.util.function.Consumer;

/** The game has the foreground window. Only that launch gets a private reply channel. */
@SuppressWarnings("deprecation")
public final class GamePrompt {
    private static final String CONNECT = "dev.openrac.launcher.CONNECT";
    private static final String RECEIVER = "receiver";
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final int TIMEOUT_MS = 60000;

    private GamePrompt() {}

    public static final class Channel {
        private ResultReceiver game;
        private Consumer<Boolean> pending;

        public void start(Intent intent) {
            game = null;
            answer(false);
            intent.putExtra(CONNECT, new ResultReceiver(MAIN) {
                @Override
                protected void onReceiveResult(int code, Bundle data) {
                    game = data.getParcelable(RECEIVER);
                }
            });
        }

        public void ask(String server, Consumer<Boolean> result) {
            MAIN.post(() -> {
                if (game == null || pending != null || !server.matches("[A-F0-9]{8}")) {
                    result.accept(false);
                    return;
                }
                pending = result;
                Bundle request = new Bundle();
                request.putString("server", server);
                request.putParcelable(RECEIVER, new ResultReceiver(MAIN) {
                    @Override
                    protected void onReceiveResult(int code, Bundle data) {
                        if (pending == result) answer(code == Activity.RESULT_OK);
                    }
                });
                game.send(0, request);
                MAIN.postDelayed(() -> {
                    if (pending == result) answer(false);
                }, TIMEOUT_MS);
            });
        }

        private void answer(boolean yes) {
            Consumer<Boolean> result = pending;
            pending = null;
            if (result != null) result.accept(yes);
        }
    }

    public static void attach(Activity activity) {
        ResultReceiver launcher = activity.getIntent().getParcelableExtra(CONNECT);
        if (launcher == null) return;
        Bundle connection = new Bundle();
        connection.putParcelable(RECEIVER, new ResultReceiver(MAIN) {
            @Override
            protected void onReceiveResult(int code, Bundle request) {
                ResultReceiver answer = request.getParcelable(RECEIVER);
                String server = request.getString("server", "");
                if (answer == null || !server.matches("[A-F0-9]{8}")) return;
                if (activity.isFinishing() || activity.isDestroyed()) {
                    answer.send(Activity.RESULT_CANCELED, null);
                    return;
                }
                boolean[] approved = {false};
                AlertDialog dialog = new AlertDialog.Builder(activity)
                        .setTitle("Online play")
                        .setMessage("You're already playing on server " + server
                                + ". Close that game? If you choose Yes, join this server again within a minute.")
                        .setNegativeButton("No", null)
                        .setPositiveButton("Yes", (d, which) -> approved[0] = true)
                        .create();
                dialog.setOnDismissListener(d -> answer.send(
                        approved[0] ? Activity.RESULT_OK : Activity.RESULT_CANCELED, null));
                dialog.show();
                dialog.getButton(AlertDialog.BUTTON_NEGATIVE).requestFocus();
                MAIN.postDelayed(dialog::dismiss, TIMEOUT_MS);
            }
        });
        launcher.send(0, connection);
    }
}
