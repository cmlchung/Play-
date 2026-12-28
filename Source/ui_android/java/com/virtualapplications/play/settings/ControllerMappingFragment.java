package com.virtualapplications.play.settings;

import android.content.Context;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.Toast;

import androidx.annotation.NonNull;
import androidx.appcompat.app.AlertDialog;
import androidx.preference.Preference;
import androidx.preference.PreferenceCategory;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.PreferenceScreen;
import androidx.preference.SwitchPreferenceCompat;

import com.virtualapplications.play.GamepadMappingManager;
import com.virtualapplications.play.GamepadMappingManager.Action;
import com.virtualapplications.play.GamepadMappingManager.Category;
import com.virtualapplications.play.R;

import java.util.EnumMap;
import java.util.Map;

public class ControllerMappingFragment extends PreferenceFragmentCompat
{
	private final Map<Action, Preference> _actionPrefs = new EnumMap<>(Action.class);
	private SwitchPreferenceCompat _leftStickPref;
	private SwitchPreferenceCompat _autoHidePadPref;

	@Override
	public void onCreatePreferences(Bundle savedInstanceState, String rootKey)
	{
		Context ctx = requireContext();
		PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(ctx);

		// General gamepad options
		PreferenceCategory generalCat = new PreferenceCategory(ctx);
		generalCat.setTitle(R.string.pref_controller_general);
		generalCat.setIconSpaceReserved(false);
		screen.addPreference(generalCat);

		_leftStickPref = new SwitchPreferenceCompat(ctx);
		_leftStickPref.setKey(GamepadMappingManager.PREF_LEFT_STICK_AS_DPAD);
		_leftStickPref.setTitle(R.string.pref_controller_left_stick_dpad_title);
		_leftStickPref.setSummary(R.string.pref_controller_left_stick_dpad_summary);
		_leftStickPref.setDefaultValue(true);
		_leftStickPref.setIconSpaceReserved(false);
		generalCat.addPreference(_leftStickPref);

		_autoHidePadPref = new SwitchPreferenceCompat(ctx);
		_autoHidePadPref.setKey(GamepadMappingManager.PREF_AUTOHIDE_VIRTUAL_PAD);
		_autoHidePadPref.setTitle(R.string.pref_controller_autohide_pad_title);
		_autoHidePadPref.setSummary(R.string.pref_controller_autohide_pad_summary);
		_autoHidePadPref.setDefaultValue(true);
		_autoHidePadPref.setIconSpaceReserved(false);
		generalCat.addPreference(_autoHidePadPref);

		addCategory(screen, ctx, R.string.pref_controller_cat_movement, Category.MOVEMENT);
		addCategory(screen, ctx, R.string.pref_controller_cat_actions, Category.ACTIONS);
		addCategory(screen, ctx, R.string.pref_controller_cat_combos, Category.COMBOS);

		// Reset to Defaults
		PreferenceCategory resetCat = new PreferenceCategory(ctx);
		resetCat.setTitle(R.string.pref_controller_cat_reset);
		resetCat.setIconSpaceReserved(false);
		screen.addPreference(resetCat);

		Preference resetPref = new Preference(ctx);
		resetPref.setKey("input.android.reset_defaults");
		resetPref.setPersistent(false);
		resetPref.setTitle(R.string.pref_controller_reset_title);
		resetPref.setSummary(R.string.pref_controller_reset_summary);
		resetPref.setIconSpaceReserved(false);
		resetPref.setOnPreferenceClickListener(p -> {
			new AlertDialog.Builder(requireContext())
					.setTitle(R.string.pref_controller_reset_title)
					.setMessage(R.string.pref_controller_reset_confirm)
					.setPositiveButton(R.string.editor_menu_reset, (d, which) -> {
						GamepadMappingManager.resetToDefaults(requireContext());
						refreshAllSummaries();
						Toast.makeText(requireContext(), R.string.pref_controller_reset_done, Toast.LENGTH_SHORT).show();
					})
					.setNegativeButton(R.string.editor_menu_cancel, null)
					.show();
			return true;
		});
		resetCat.addPreference(resetPref);

		setPreferenceScreen(screen);
		refreshAllSummaries();
	}

	private void addCategory(PreferenceScreen screen, Context ctx, int titleResId, Category category)
	{
		PreferenceCategory cat = new PreferenceCategory(ctx);
		cat.setTitle(titleResId);
		cat.setIconSpaceReserved(false);
		screen.addPreference(cat);

		for(Action action : Action.values())
		{
			if(action.category != category) continue;
			Preference pref = new Preference(ctx);
			pref.setKey(action.prefKey);
			pref.setPersistent(false);
			pref.setTitle(action.label);
			pref.setIconSpaceReserved(false);
			pref.setOnPreferenceClickListener(p -> {
				showCaptureDialog(action);
				return true;
			});
			cat.addPreference(pref);
			_actionPrefs.put(action, pref);
		}
	}

	private void refreshAllSummaries()
	{
		Context ctx = getContext();
		if(ctx == null) return;
		for(Map.Entry<Action, Preference> entry : _actionPrefs.entrySet())
		{
			int code = GamepadMappingManager.getBinding(ctx, entry.getKey());
			entry.getValue().setSummary(GamepadMappingManager.getInputName(code));
		}
		if(_leftStickPref != null)
		{
			_leftStickPref.setChecked(GamepadMappingManager.isLeftStickAsDpadEnabled(ctx));
		}
		if(_autoHidePadPref != null)
		{
			_autoHidePadPref.setChecked(GamepadMappingManager.isAutoHideVirtualPadEnabled(ctx));
		}
	}

	private void showCaptureDialog(Action action)
	{
		Context ctx = requireContext();
		int current = GamepadMappingManager.getBinding(ctx, action);
		KeyCaptureDialog dialog = new KeyCaptureDialog(ctx, action, current, capturedCode -> {
			Action displaced = GamepadMappingManager.setBinding(ctx, action, capturedCode);
			refreshAllSummaries();
			if(displaced != null)
			{
				Toast.makeText(
						ctx,
						String.format("Unbound %s (reassigned to %s)", displaced.label, action.label),
						Toast.LENGTH_SHORT
				).show();
			}
		});
		dialog.show();
	}

	private interface OnInputCapturedListener
	{
		void onCaptured(int inputCode);
	}

	/**
	 * AlertDialog subclass that intercepts hardware key and analog trigger/hat events directly in
	 * dispatchKeyEvent / dispatchGenericMotionEvent so Android dialog navigation never swallows
	 * D-Pad, A, B, Start, L2, R2, or Hat inputs.
	 */
	private static class KeyCaptureDialog extends AlertDialog
	{
		private final OnInputCapturedListener _listener;
		private final long _openUptimeMs;
		private boolean _captured = false;

		KeyCaptureDialog(@NonNull Context context, Action action, int currentCode, OnInputCapturedListener listener)
		{
			super(context);
			_listener = listener;
			_openUptimeMs = SystemClock.uptimeMillis();
			setTitle(action.label);
			setMessage("Press any gamepad button, trigger, or key...\n\nCurrent: " + GamepadMappingManager.getInputName(currentCode));
			setButton(BUTTON_NEUTRAL, "Clear", (d, which) -> {
				if(!_captured)
				{
					_captured = true;
					_listener.onCaptured(GamepadMappingManager.INPUT_UNBOUND);
				}
			});
			setButton(BUTTON_NEGATIVE, context.getString(R.string.editor_menu_cancel), (d, which) -> cancel());
		}

		private void finishCapture(int inputCode)
		{
			if(_captured) return;
			if(SystemClock.uptimeMillis() - _openUptimeMs < 150) return;
			_captured = true;
			_listener.onCaptured(inputCode);
			dismiss();
		}

		@Override
		public boolean dispatchKeyEvent(@NonNull KeyEvent event)
		{
			int keyCode = event.getKeyCode();
			if(keyCode == KeyEvent.KEYCODE_BACK)
			{
				if(event.getAction() == KeyEvent.ACTION_UP)
				{
					cancel();
				}
				return true;
			}
			if(GamepadMappingManager.isIgnorableKeyCode(keyCode))
			{
				return super.dispatchKeyEvent(event);
			}
			if(event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0)
			{
				finishCapture(GamepadMappingManager.normalizeKeyCode(keyCode));
			}
			return true;
		}

		@Override
		public boolean dispatchGenericMotionEvent(@NonNull MotionEvent event)
		{
			if((event.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) != 0 &&
					event.getActionMasked() == MotionEvent.ACTION_MOVE)
			{
				float l2 = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
				if(l2 > 0.5f)
				{
					finishCapture(GamepadMappingManager.INPUT_L2);
					return true;
				}
				float r2 = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
				if(r2 > 0.5f)
				{
					finishCapture(GamepadMappingManager.INPUT_R2);
					return true;
				}
				float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
				if(hatX < -0.5f)
				{
					finishCapture(KeyEvent.KEYCODE_DPAD_LEFT);
					return true;
				}
				if(hatX > 0.5f)
				{
					finishCapture(KeyEvent.KEYCODE_DPAD_RIGHT);
					return true;
				}
				float hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
				if(hatY < -0.5f)
				{
					finishCapture(KeyEvent.KEYCODE_DPAD_UP);
					return true;
				}
				if(hatY > 0.5f)
				{
					finishCapture(KeyEvent.KEYCODE_DPAD_DOWN);
					return true;
				}
			}
			return super.dispatchGenericMotionEvent(event);
		}
	}
}
