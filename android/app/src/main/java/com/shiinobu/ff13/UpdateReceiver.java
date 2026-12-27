package com.shiinobu.ff13;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;

/** What Android did with the update that Updater handed over. */
public final class UpdateReceiver extends BroadcastReceiver {
    @SuppressWarnings("deprecation")
    @Override
    public void onReceive(Context context, Intent intent) {
        int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_SUCCESS) return;
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
            if (confirm != null) {
                Updater.confirm(context, confirm);
                return;
            }
        }
        Updater.installEnded(context, status == PackageInstaller.STATUS_FAILURE_ABORTED,
            status + " " + intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
    }
}
