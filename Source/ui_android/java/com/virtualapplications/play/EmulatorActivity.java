package com.virtualapplications.play;

import android.app.*;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.*;

import androidx.drawerlayout.widget.DrawerLayout;

import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.StyleSpan;
import android.util.*;
import android.view.*;
import android.widget.*;
import android.widget.Toast;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

import static com.virtualapplications.play.Constants.PREF_EMU_GENERAL_SHOWFPS;
import static com.virtualapplications.play.Constants.PREF_EMU_GENERAL_SHOWVIRTUALPAD;

public class EmulatorActivity extends Activity
{
	private static volatile boolean sIsRunning = false;

	public static boolean isRunning()
	{
		return sIsRunning;
	}

	private static final int _settingsIntentRequestCode = 0xBEEF;
	private final Handler _statsTimerHandler = new Handler();
	private Runnable _statsTimerRunnable;
	private final Handler _spectateOverlayHandler = new Handler();
	private Runnable _spectateOverlayRunnable;
	private TextView _fpsTextView;
	private TextView _profileTextView;
	private View _spectateOverlayView;
	private GradientDrawable _spectateOverlayBg;
	private TextView _spectateStallView;
	private TextView _spectateHeaderView;
	private TextView _spectateMatchView;
	private android.widget.LinearLayout _spectateInputRow;
	private TextView _spectateInputDirView;
	private GradientDrawable _spectateInputDirBg;
	private final TextView[] _spectateInputBtnViews = new TextView[4];
	private final GradientDrawable[] _spectateInputBtnBgs = new GradientDrawable[4];
	private String _lastSpectateRaw = "";
	private boolean _lastSpectateStallActive = false;
	private boolean _spectateFastPoll = false;
	private int _lastSpectateInputMask = -1;
	private boolean _surfaceCreated = false;
	private boolean _activityRunning = false;
	private boolean _l2AnalogPressed = false;
	private boolean _r2AnalogPressed = false;
	private boolean _hatUpPressed = false;
	private boolean _hatDownPressed = false;
	private boolean _hatLeftPressed = false;
	private boolean _hatRightPressed = false;
	private boolean _leftStickAsDpad = true;
	private boolean _autoHideVirtualPad = true;
	private boolean _virtualPadAutoHidden = false;
	private Map<Integer, List<GamepadMappingManager.Action>> _gamepadInputMap = new HashMap<>();
	private final Map<Integer, int[]> _activeSourceButtons = new HashMap<>();
	private final int[] _logicalButtonHoldCount = new int[InputManagerConstants.MAX];
	private static final int SRC_AXIS_L2 = -101;
	private static final int SRC_AXIS_R2 = -102;
	private static final int SRC_HAT_UP = -103;
	private static final int SRC_HAT_DOWN = -104;
	private static final int SRC_HAT_LEFT = -105;
	private static final int SRC_HAT_RIGHT = -106;
	protected EmulatorDrawerFragment _drawerFragment;

	public static void RegisterPreferences()
	{
		SettingsManager.registerPreferenceBoolean(PREF_EMU_GENERAL_SHOWFPS, false);
		SettingsManager.registerPreferenceBoolean(PREF_EMU_GENERAL_SHOWVIRTUALPAD, true);
	}

	@Override
	protected void onCreate(Bundle savedInstanceState)
	{
		super.onCreate(savedInstanceState);
		sIsRunning = true;
		//Log.w(Constants.TAG, "EmulatorActivity - onCreate");

		ThemeManager.applyTheme(this, null);
		setContentView(R.layout.emulator);
		setupWindow();
		reloadGamepadMappings();

		_drawerFragment = (EmulatorDrawerFragment)getFragmentManager().findFragmentById(R.id.emulator_drawer);
		_drawerFragment.setEventListener(
				new EmulatorDrawerFragment.EventListener()
				{
					@Override
					public void onExitSelected()
					{
						sIsRunning = false;
						finish();
					}

					@Override
					public void onSaveStateSelected()
					{
						int messageStringId = R.string.emulator_save_state_ok;
						try
						{
							NativeInterop.saveState(0);
						}
						catch(Exception e)
						{
							messageStringId = R.string.emulator_save_state_fail;
						}
						Toast toast = Toast.makeText(
								getApplicationContext(), getString(messageStringId), Toast.LENGTH_SHORT
						);
						toast.show();
						_drawerFragment.closeDrawer();
					}

					@Override
					public void onLoadStateSelected()
					{
						int messageStringId = R.string.emulator_load_state_ok;
						try
						{
							NativeInterop.loadState(0);
						}
						catch(Exception e)
						{
							messageStringId = R.string.emulator_load_state_fail;
						}
						Toast toast = Toast.makeText(
								getApplicationContext(), getString(messageStringId), Toast.LENGTH_SHORT
						);
						toast.show();
						_drawerFragment.closeDrawer();
					}

					@Override
					public void onSettingsSelected()
					{
						Intent intent = new Intent(getApplicationContext(), SettingsActivity.class);
						startActivityForResult(intent, _settingsIntentRequestCode);
					}
				}
		);

		View fragmentView = findViewById(R.id.emulator_drawer);
		DrawerLayout drawerLayout = findViewById(R.id.emulator_drawer_layout);
		_drawerFragment.setUp(fragmentView, drawerLayout);

		_fpsTextView = findViewById(R.id.emulator_fps);
		_profileTextView = findViewById(R.id.emulator_profile);
		_spectateOverlayView = findViewById(R.id.emulator_spectate_overlay);
		_spectateStallView = findViewById(R.id.emulator_spectate_stall);
		_spectateHeaderView = findViewById(R.id.emulator_spectate_header);
		_spectateMatchView = findViewById(R.id.emulator_spectate_match);
		_spectateInputRow = findViewById(R.id.emulator_spectate_inputs);
		if(_spectateOverlayView != null)
		{
			float density = getResources().getDisplayMetrics().density;
			_spectateOverlayBg = new GradientDrawable();
			_spectateOverlayBg.setColor(0xC00F172A);
			_spectateOverlayBg.setCornerRadius(10f * density);
			_spectateOverlayBg.setStroke(Math.max(1, Math.round(1f * density)), 0x5A94A3B8);
			_spectateOverlayView.setBackground(_spectateOverlayBg);

			if(_spectateInputRow != null)
			{
				int hPx = Math.round(18f * density);
				int dirWPx = Math.round(24f * density);
				int btnWPx = Math.round(20f * density);
				int gapPx = Math.round(4f * density);
				float radiusPx = 5f * density;
				int strokePx = Math.max(1, Math.round(1f * density));

				_spectateInputDirBg = new GradientDrawable();
				_spectateInputDirBg.setCornerRadius(radiusPx);
				_spectateInputDirBg.setColor(0xC81E293B);
				_spectateInputDirBg.setStroke(strokePx, 0xA0475569);

				_spectateInputDirView = new TextView(this);
				_spectateInputDirView.setGravity(android.view.Gravity.CENTER);
				_spectateInputDirView.setText("\u2022");
				_spectateInputDirView.setTextSize(11f);
				_spectateInputDirView.setTypeface(Typeface.DEFAULT_BOLD);
				_spectateInputDirView.setTextColor(0xFF64748B);
				_spectateInputDirView.setBackground(_spectateInputDirBg);
				android.widget.LinearLayout.LayoutParams dirLp = new android.widget.LinearLayout.LayoutParams(dirWPx, hPx);
				_spectateInputRow.addView(_spectateInputDirView, dirLp);

				String[] btnLabels = new String[]{"1", "2", "3", "4"};
				for(int i = 0; i < 4; i++)
				{
					GradientDrawable bg = new GradientDrawable();
					bg.setCornerRadius(radiusPx);
					bg.setColor(0xC81E293B);
					bg.setStroke(strokePx, 0xA0475569);
					_spectateInputBtnBgs[i] = bg;

					TextView tv = new TextView(this);
					tv.setGravity(android.view.Gravity.CENTER);
					tv.setText(btnLabels[i]);
					tv.setTextSize(10.5f);
					tv.setTypeface(Typeface.DEFAULT_BOLD);
					tv.setTextColor(0xFF64748B);
					tv.setBackground(bg);
					android.widget.LinearLayout.LayoutParams lp = new android.widget.LinearLayout.LayoutParams(btnWPx, hPx);
					lp.leftMargin = gapPx;
					_spectateInputRow.addView(tv, lp);
					_spectateInputBtnViews[i] = tv;
				}
			}
		}

		_spectateOverlayRunnable =
				() -> {
					updateSpectateOverlay();
					if(_activityRunning)
					{
						_spectateOverlayHandler.postDelayed(_spectateOverlayRunnable, _spectateFastPoll ? 16 : 200);
					}
				};

		_statsTimerRunnable =
				() -> {
					int frames = StatsManager.getFrames();
					int drawCalls = StatsManager.getDrawCalls();
					int dcpf = frames != 0 ? drawCalls / frames : 0;
					_fpsTextView.setText(String.format("%d f/s, %d dc/f", frames, dcpf));
					if(StatsManager.isProfiling())
					{
						String profilingInfo = StatsManager.getProfilingInfo();
						_profileTextView.setText(profilingInfo);
					}
					StatsManager.clearStats();
					_statsTimerHandler.postDelayed(_statsTimerRunnable, 1000);
				};
	}

	@Override
	protected void onPostCreate(Bundle savedInstanceState)
	{
		super.onPostCreate(savedInstanceState);

		SurfaceView renderView = findViewById(R.id.emulator_view);
		SurfaceHolder holder = renderView.getHolder();
		holder.addCallback(new SurfaceCallback());

		updateOnScreenWidgets();
	}

	@Override
	public void onAttachedToWindow()
	{
		super.onAttachedToWindow();
		if(Build.VERSION.SDK_INT >= Build.VERSION_CODES.P)
		{
			DisplayCutout displayCutout = getWindow().getDecorView().getRootWindowInsets().getDisplayCutout();
			if(displayCutout != null)
			{
				_fpsTextView.setX(displayCutout.getSafeInsetLeft());
			}
		}
	}

	@Override
	protected void onActivityResult(int requestCode, int resultCode, Intent data)
	{
		if(requestCode == _settingsIntentRequestCode)
		{
			reloadGamepadMappings();
			updateOnScreenWidgets();
			NativeInterop.notifyPreferencesChanged();
		}
		super.onActivityResult(requestCode, resultCode, data);
	}

	@Override
	public void onWindowFocusChanged(boolean hasFocus)
	{
		super.onWindowFocusChanged(hasFocus);
		if(hasFocus)
		{
			setupWindow();
		}
	}

	@Override
	public void onPause()
	{
		super.onPause();
		resetMotionInputs();
		_activityRunning = false;
		_spectateOverlayHandler.removeCallbacks(_spectateOverlayRunnable);
		updateVirtualMachineState();
	}

	@Override
	public void onResume()
	{
		super.onResume();
		reloadGamepadMappings();
		updateOnScreenWidgets();
		_activityRunning = true;
		updateVirtualMachineState();
		_spectateOverlayHandler.removeCallbacks(_spectateOverlayRunnable);
		_spectateOverlayHandler.post(_spectateOverlayRunnable);
	}

	@Override
	public void onDestroy()
	{
		sIsRunning = false;
		stopStatsTimer();
		_spectateOverlayHandler.removeCallbacks(_spectateOverlayRunnable);
		super.onDestroy();
	}

	private void reloadGamepadMappings()
	{
		resetMotionInputs();
		_gamepadInputMap = GamepadMappingManager.loadInputMap(this);
		_leftStickAsDpad = GamepadMappingManager.isLeftStickAsDpadEnabled(this);
		boolean newAutoHide = GamepadMappingManager.isAutoHideVirtualPadEnabled(this);
		if(!newAutoHide)
		{
			_virtualPadAutoHidden = false;
		}
		_autoHideVirtualPad = newAutoHide;
	}

	private void hideVirtualPadForGamepad()
	{
		if(_autoHideVirtualPad && !_virtualPadAutoHidden)
		{
			_virtualPadAutoHidden = true;
			View virtualPadView = findViewById(R.id.emulator_virtualpad);
			if(virtualPadView != null)
			{
				virtualPadView.setVisibility(View.GONE);
			}
		}
	}

	@Override
	public boolean dispatchTouchEvent(MotionEvent ev)
	{
		boolean handled = super.dispatchTouchEvent(ev);
		if(ev.getActionMasked() == MotionEvent.ACTION_DOWN &&
				_virtualPadAutoHidden &&
				(_drawerFragment == null || !_drawerFragment.isDrawerOpened()))
		{
			_virtualPadAutoHidden = false;
			if(SettingsManager.getPreferenceBoolean(PREF_EMU_GENERAL_SHOWVIRTUALPAD))
			{
				View virtualPadView = findViewById(R.id.emulator_virtualpad);
				if(virtualPadView != null)
				{
					virtualPadView.setVisibility(View.VISIBLE);
				}
			}
		}
		return handled;
	}

	private boolean setPhysicalInputState(int sourceId, int normalizedInputCode, boolean pressed)
	{
		if(pressed)
		{
			if(_activeSourceButtons.containsKey(sourceId))
			{
				return true;
			}
			List<GamepadMappingManager.Action> actions = _gamepadInputMap.get(normalizedInputCode);
			if(actions == null || actions.isEmpty())
			{
				return false;
			}
			boolean[] seen = new boolean[InputManagerConstants.MAX];
			int count = 0;
			for(GamepadMappingManager.Action action : actions)
			{
				for(int btn : action.logicalButtons)
				{
					if(btn >= 0 && btn < InputManagerConstants.MAX && !seen[btn])
					{
						seen[btn] = true;
						count++;
					}
				}
			}
			int[] btns = new int[count];
			int idx = 0;
			for(int b = 0; b < InputManagerConstants.MAX; b++)
			{
				if(seen[b])
				{
					btns[idx++] = b;
					if(_logicalButtonHoldCount[b] == 0)
					{
						InputManager.setButtonState(b, true);
					}
					_logicalButtonHoldCount[b]++;
				}
			}
			_activeSourceButtons.put(sourceId, btns);
			hideVirtualPadForGamepad();
			return true;
		}
		else
		{
			int[] prevBtns = _activeSourceButtons.remove(sourceId);
			if(prevBtns == null)
			{
				return _gamepadInputMap.containsKey(normalizedInputCode);
			}
			for(int b : prevBtns)
			{
				if(b >= 0 && b < InputManagerConstants.MAX && _logicalButtonHoldCount[b] > 0)
				{
					_logicalButtonHoldCount[b]--;
					if(_logicalButtonHoldCount[b] == 0)
					{
						InputManager.setButtonState(b, false);
					}
				}
			}
			return true;
		}
	}

	@Override
	public boolean dispatchKeyEvent(KeyEvent event)
	{
		if(_drawerFragment.isDrawerOpened())
		{
			return super.dispatchKeyEvent(event);
		}
		int action = event.getAction();
		if(action == KeyEvent.ACTION_DOWN || action == KeyEvent.ACTION_UP)
		{
			int rawKeyCode = event.getKeyCode();
			if(rawKeyCode != KeyEvent.KEYCODE_BACK && !GamepadMappingManager.isIgnorableKeyCode(rawKeyCode))
			{
				int normalized = GamepadMappingManager.normalizeKeyCode(rawKeyCode);
				boolean pressed = action == KeyEvent.ACTION_DOWN;
				if(setPhysicalInputState(rawKeyCode, normalized, pressed))
				{
					return true;
				}
			}
		}
		//Log.w(Constants.TAG, String.format("Key event %d, device id %d.", event.getKeyCode(), event.getDeviceId()));
		return super.dispatchKeyEvent(event);
	}

	@Override
	public boolean dispatchGenericMotionEvent(MotionEvent event)
	{
		if(_drawerFragment.isDrawerOpened())
		{
			return super.dispatchGenericMotionEvent(event);
		}
		if((event.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) != 0 &&
				event.getActionMasked() == MotionEvent.ACTION_MOVE)
		{
			float lx = _leftStickAsDpad ? event.getAxisValue(MotionEvent.AXIS_X) : 0.0f;
			float ly = _leftStickAsDpad ? event.getAxisValue(MotionEvent.AXIS_Y) : 0.0f;
			float rx = event.getAxisValue(MotionEvent.AXIS_Z);
			float ry = event.getAxisValue(MotionEvent.AXIS_RZ);
			InputManager.setAxisState(InputManagerConstants.ANALOG_LEFT_X, lx);
			InputManager.setAxisState(InputManagerConstants.ANALOG_LEFT_Y, ly);
			InputManager.setAxisState(InputManagerConstants.ANALOG_RIGHT_X, rx);
			InputManager.setAxisState(InputManagerConstants.ANALOG_RIGHT_Y, ry);
			if(_leftStickAsDpad && (lx * lx + ly * ly) >= 0.1225f)
			{
				hideVirtualPadForGamepad();
			}

			float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
			float hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
			boolean hatLeft = hatX < -0.5f;
			boolean hatRight = hatX > 0.5f;
			boolean hatUp = hatY < -0.5f;
			boolean hatDown = hatY > 0.5f;
			if(hatLeft != _hatLeftPressed)
			{
				_hatLeftPressed = hatLeft;
				setPhysicalInputState(SRC_HAT_LEFT, KeyEvent.KEYCODE_DPAD_LEFT, hatLeft);
			}
			if(hatRight != _hatRightPressed)
			{
				_hatRightPressed = hatRight;
				setPhysicalInputState(SRC_HAT_RIGHT, KeyEvent.KEYCODE_DPAD_RIGHT, hatRight);
			}
			if(hatUp != _hatUpPressed)
			{
				_hatUpPressed = hatUp;
				setPhysicalInputState(SRC_HAT_UP, KeyEvent.KEYCODE_DPAD_UP, hatUp);
			}
			if(hatDown != _hatDownPressed)
			{
				_hatDownPressed = hatDown;
				setPhysicalInputState(SRC_HAT_DOWN, KeyEvent.KEYCODE_DPAD_DOWN, hatDown);
			}

			float l2 = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
			float r2 = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
			boolean l2Pressed = l2 > 0.5f;
			boolean r2Pressed = r2 > 0.5f;
			if(l2Pressed != _l2AnalogPressed)
			{
				_l2AnalogPressed = l2Pressed;
				setPhysicalInputState(SRC_AXIS_L2, GamepadMappingManager.INPUT_L2, l2Pressed);
			}
			if(r2Pressed != _r2AnalogPressed)
			{
				_r2AnalogPressed = r2Pressed;
				setPhysicalInputState(SRC_AXIS_R2, GamepadMappingManager.INPUT_R2, r2Pressed);
			}
			//Log.w(Constants.TAG, String.format("lx: %f, ly: %f, rx: %f, ry: %f", lx, ly, rx, ry));
			return true;
		}
		return super.dispatchGenericMotionEvent(event);
	}

	private void resetMotionInputs()
	{
		_hatUpPressed = false;
		_hatDownPressed = false;
		_hatLeftPressed = false;
		_hatRightPressed = false;
		_l2AnalogPressed = false;
		_r2AnalogPressed = false;
		_activeSourceButtons.clear();
		boolean vmReady = false;
		try
		{
			vmReady = NativeInterop.isVirtualMachineCreated();
		}
		catch(Throwable ignored)
		{
		}
		for(int b = 0; b < InputManagerConstants.MAX; b++)
		{
			if(_logicalButtonHoldCount[b] > 0)
			{
				_logicalButtonHoldCount[b] = 0;
				if(vmReady)
				{
					InputManager.setButtonState(b, false);
				}
			}
		}
		if(vmReady)
		{
			InputManager.setAxisState(InputManagerConstants.ANALOG_LEFT_X, 0.0f);
			InputManager.setAxisState(InputManagerConstants.ANALOG_LEFT_Y, 0.0f);
		}
	}

	@Override
	public void onBackPressed()
	{
		if(_drawerFragment.isDrawerOpened())
		{
			_drawerFragment.closeDrawer();
		}
		else
		{
			_drawerFragment.openDrawer();
		}
	}

	private static void appendSpan(SpannableStringBuilder sb, String text, int color, boolean bold)
	{
		if(text == null || text.isEmpty()) return;
		int start = sb.length();
		sb.append(text);
		int end = sb.length();
		sb.setSpan(new ForegroundColorSpan(color), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
		if(bold)
		{
			sb.setSpan(new StyleSpan(Typeface.BOLD), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
		}
	}

	private void updateSpectateOverlay()
	{
		if(_spectateOverlayView == null) return;
		String raw = "";
		try
		{
			if(NativeInterop.isVirtualMachineCreated())
			{
				raw = NativeInterop.getSpectateOverlayInfo();
				if(raw == null) raw = "";
			}
		}
		catch(Throwable ignored)
		{
			raw = "";
		}

		if(raw.equals(_lastSpectateRaw))
		{
			return;
		}
		_lastSpectateRaw = raw;

		if(raw.isEmpty())
		{
			_spectateFastPoll = false;
			_lastSpectateInputMask = -1;
			if(_spectateInputRow != null) _spectateInputRow.setVisibility(View.GONE);
			_spectateOverlayView.setVisibility(View.GONE);
			return;
		}

		String[] parts = raw.split("\n", -1);
		int mode = 0;
		try
		{
			if(parts.length > 0) mode = Integer.parseInt(parts[0]);
		}
		catch(Exception ignored)
		{
			mode = 0;
		}
		String viewing = parts.length > 1 ? parts[1] : "";
		String teamBlue = parts.length > 2 ? parts[2] : "";
		String teamRed = parts.length > 3 ? parts[3] : "";
		String nextUp = parts.length > 4 ? parts[4] : "";
		String stallText = parts.length > 5 ? parts[5] : "";
		int pingMs = -1;
		if(parts.length > 6 && !parts[6].isEmpty())
		{
			try
			{
				pingMs = Integer.parseInt(parts[6]);
			}
			catch(Exception ignored)
			{
				pingMs = -1;
			}
		}
		int replayFlags = 0;
		if(parts.length > 7 && !parts[7].isEmpty())
		{
			try
			{
				replayFlags = Integer.parseInt(parts[7]);
			}
			catch(Exception ignored)
			{
				replayFlags = 0;
			}
		}
		int replaySpeedPct = replayFlags & 0xFF;
		if(replaySpeedPct < 25 || replaySpeedPct > 200) replaySpeedPct = 100;
		boolean replayPaused = (replayFlags & 0x100) != 0;
		boolean replayEnded = (replayFlags & 0x200) != 0;
		int viewedInputMask = 0;
		if(parts.length > 8 && !parts[8].isEmpty())
		{
			try
			{
				viewedInputMask = Integer.parseInt(parts[8]) & 0xFF;
			}
			catch(Exception ignored)
			{
				viewedInputMask = 0;
			}
		}
		boolean showInputs = (mode == 3) || (mode == 4 && !replayEnded);
		_spectateFastPoll = showInputs;
		if(_spectateInputRow != null)
		{
			if(!showInputs)
			{
				_spectateInputRow.setVisibility(View.GONE);
				_lastSpectateInputMask = -1;
			}
			else
			{
				_spectateInputRow.setVisibility(View.VISIBLE);
				if(viewedInputMask != _lastSpectateInputMask)
				{
					_lastSpectateInputMask = viewedInputMask;
					float density = getResources().getDisplayMetrics().density;
					int strokePx = Math.max(1, Math.round(1f * density));
					boolean r = (viewedInputMask & 0x01) != 0;
					boolean l = (viewedInputMask & 0x02) != 0;
					boolean d = (viewedInputMask & 0x04) != 0;
					boolean u = (viewedInputMask & 0x08) != 0;
					int dx = (r ? 1 : 0) - (l ? 1 : 0);
					int dy = (d ? 1 : 0) - (u ? 1 : 0);
					String dirGlyph = "\u2022";
					if(dx == 0 && dy < 0) dirGlyph = "\u2191";
					else if(dx == 0 && dy > 0) dirGlyph = "\u2193";
					else if(dx < 0 && dy == 0) dirGlyph = "\u2190";
					else if(dx > 0 && dy == 0) dirGlyph = "\u2192";
					else if(dx < 0 && dy < 0) dirGlyph = "\u2196";
					else if(dx > 0 && dy < 0) dirGlyph = "\u2197";
					else if(dx < 0 && dy > 0) dirGlyph = "\u2199";
					else if(dx > 0 && dy > 0) dirGlyph = "\u2198";
					boolean dirActive = (dx != 0 || dy != 0);
					if(_spectateInputDirView != null && _spectateInputDirBg != null)
					{
						_spectateInputDirView.setText(dirGlyph);
						_spectateInputDirView.setTextColor(dirActive ? 0xFF0F172A : 0xFF64748B);
						_spectateInputDirBg.setColor(dirActive ? 0xFF38BDF8 : 0xC81E293B);
						_spectateInputDirBg.setStroke(strokePx, dirActive ? 0xFF7DD3FC : 0xA0475569);
					}
					for(int i = 0; i < 4; i++)
					{
						if(_spectateInputBtnViews[i] == null || _spectateInputBtnBgs[i] == null) continue;
						boolean pressed = (viewedInputMask & (0x10 << i)) != 0;
						_spectateInputBtnViews[i].setTextColor(pressed ? 0xFF0F172A : 0xFF64748B);
						_spectateInputBtnBgs[i].setColor(pressed ? 0xFF38BDF8 : 0xC81E293B);
						_spectateInputBtnBgs[i].setStroke(strokePx, pressed ? 0xFF7DD3FC : 0xA0475569);
					}
				}
			}
		}

		boolean stallActive = !stallText.isEmpty();
		if(_spectateOverlayBg != null && stallActive != _lastSpectateStallActive)
		{
			_lastSpectateStallActive = stallActive;
			float density = getResources().getDisplayMetrics().density;
			int strokePx = Math.max(1, Math.round(1f * density));
			if(stallActive)
			{
				_spectateOverlayBg.setColor(0xDA1E140A);
				_spectateOverlayBg.setStroke(strokePx, 0xB9F59E0B);
			}
			else
			{
				_spectateOverlayBg.setColor(0xC00F172A);
				_spectateOverlayBg.setStroke(strokePx, 0x5A94A3B8);
			}
		}

		if(_spectateStallView != null)
		{
			if(stallActive)
			{
				SpannableStringBuilder stall = new SpannableStringBuilder();
				appendSpan(stall, "\u25CF ", 0xFFF59E0B, true);
				appendSpan(stall, stallText, 0xFFFDE68A, true);
				_spectateStallView.setText(stall);
				_spectateStallView.setVisibility(View.VISIBLE);
			}
			else
			{
				_spectateStallView.setText("");
				_spectateStallView.setVisibility(View.GONE);
			}
		}

		SpannableStringBuilder header = new SpannableStringBuilder();
		if(mode == 3)
		{
			appendSpan(header, "\u25CF SPECTATING", 0xFF4ADE80, true);
			appendSpan(header, "   Viewing: " + viewing, 0xFFF8FAFC, true);
			appendSpan(header, "   \u25C0/\u25B6 Switch", 0xFF94A3B8, false);
		}
		else if(mode == 4)
		{
			if(replayEnded)
			{
				appendSpan(header, "\u25CF REPLAY ENDED", 0xFF60A5FA, true);
				appendSpan(header, "   \u25A1 Restart", 0xFFCBD5E1, false);
			}
			else
			{
				if(replayPaused)
				{
					appendSpan(header, "\u25CF PAUSED", 0xFFFBBF24, true);
				}
				else
				{
					appendSpan(header, "\u25CF REPLAY", 0xFF60A5FA, true);
				}
				appendSpan(header, "   Viewing: " + viewing, 0xFFF8FAFC, true);
				appendSpan(header, "   \u25C0/\u25B6 POV  ", 0xFF94A3B8, false);
				String spLabel;
				if(replaySpeedPct % 100 == 0) spLabel = (replaySpeedPct / 100) + "x";
				else if(replaySpeedPct % 50 == 0) spLabel = (replaySpeedPct / 100) + "." + ((replaySpeedPct % 100) / 10) + "x";
				else spLabel = String.format(java.util.Locale.US, "%d.%02dx", replaySpeedPct / 100, replaySpeedPct % 100);
				int spColor = (replaySpeedPct < 100) ? 0xFF38BDF8 : (replaySpeedPct > 100 ? 0xFFFBBF24 : 0xFF94A3B8);
				appendSpan(header, "\u25B2/\u25BC " + spLabel, spColor, replaySpeedPct != 100);
				appendSpan(header, replayPaused ? "  \u00D7 Resume  \u25A1 Restart" : "  \u00D7 Pause  \u25A1 Restart", 0xFF94A3B8, false);
			}
		}
		else if(mode == 2)
		{
			appendSpan(header, "\u25CF STANDBY QUEUE", 0xFFFBBF24, true);
			appendSpan(header, "   Waiting for next match...", 0xFFCBD5E1, false);
		}
		_spectateHeaderView.setText(header);
		_spectateHeaderView.setVisibility(header.length() > 0 ? View.VISIBLE : View.GONE);

		SpannableStringBuilder match = new SpannableStringBuilder();
		boolean hasLeft = false;
		if(!teamBlue.isEmpty() && !teamRed.isEmpty())
		{
			appendSpan(match, teamBlue, 0xFF7DD3FC, true);
			appendSpan(match, "  vs  ", 0xFF94A3B8, false);
			appendSpan(match, teamRed, 0xFFFDA4AF, true);
			hasLeft = true;
		}
		else if(!teamBlue.isEmpty())
		{
			appendSpan(match, "Playing: ", 0xFF94A3B8, false);
			appendSpan(match, teamBlue, 0xFFE2E8F0, true);
			hasLeft = true;
		}
		else if(!teamRed.isEmpty())
		{
			appendSpan(match, teamRed, 0xFFFDA4AF, true);
			hasLeft = true;
		}

		if(!nextUp.isEmpty())
		{
			if(hasLeft)
			{
				appendSpan(match, "   \u2502   ", 0xFF64748B, false);
			}
			appendSpan(match, "Next: ", 0xFF94A3B8, false);
			appendSpan(match, nextUp, 0xFFFDE68A, true);
		}

		if(pingMs >= 0)
		{
			if(match.length() > 0)
			{
				appendSpan(match, "   \u2502   ", 0xFF64748B, false);
			}
			int pingColor = (pingMs >= 180) ? 0xFFF87171 : (pingMs > 100 ? 0xFFFBBF24 : 0xFF4ADE80);
			appendSpan(match, pingMs + "ms", pingColor, true);
		}

		if(header.length() == 0 && match.length() == 0 && !stallActive)
		{
			_spectateOverlayView.setVisibility(View.GONE);
			return;
		}
		_spectateMatchView.setText(match);
		_spectateMatchView.setVisibility(match.length() > 0 ? View.VISIBLE : View.GONE);
		_spectateOverlayView.setVisibility(View.VISIBLE);
	}

	private void startStatsTimer()
	{
		_statsTimerHandler.postDelayed(_statsTimerRunnable, 1000);
	}

	private void stopStatsTimer()
	{
		_statsTimerHandler.removeCallbacks(_statsTimerRunnable);
	}

	private void setupWindow()
	{
		getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
		getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE |
				View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION |
				View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN |
				View.SYSTEM_UI_FLAG_HIDE_NAVIGATION |
				View.SYSTEM_UI_FLAG_FULLSCREEN |
				View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
	}

	private void updateVirtualMachineState()
	{
		//State must not be touched if surface wasn't created
		if(!_surfaceCreated) return;
		if(_activityRunning)
		{
			NativeInterop.resumeVirtualMachine();
		}
		else
		{
			NativeInterop.pauseVirtualMachine();
		}
	}

	private void updateOnScreenWidgets()
	{
		View virtualPadView = findViewById(R.id.emulator_virtualpad);
		boolean showPad = SettingsManager.getPreferenceBoolean(PREF_EMU_GENERAL_SHOWVIRTUALPAD)
				&& !(_autoHideVirtualPad && _virtualPadAutoHidden);
		virtualPadView.setVisibility(showPad ? View.VISIBLE : View.GONE);

		boolean fpsVisible = SettingsManager.getPreferenceBoolean(PREF_EMU_GENERAL_SHOWFPS) || StatsManager.isProfiling();

		_fpsTextView.setVisibility(fpsVisible ? View.VISIBLE : View.GONE);
		_profileTextView.setVisibility(fpsVisible ? View.VISIBLE : View.GONE);

		stopStatsTimer();
		if(fpsVisible)
		{
			startStatsTimer();
		}
	}

	private class SurfaceCallback implements SurfaceHolder.Callback
	{
		@Override
		public void surfaceChanged(SurfaceHolder holder, int format, int width, int height)
		{
			//Log.w(Constants.TAG, String.format("surfaceChanged -> format: %d, width: %d, height: %d", format, width, height));
			Surface surface = holder.getSurface();
			NativeInterop.setupGsHandler(surface);
			_surfaceCreated = true;
			updateVirtualMachineState();
		}

		@Override
		public void surfaceCreated(SurfaceHolder holder)
		{
			Log.w(Constants.TAG, "surfaceCreated");
		}

		@Override
		public void surfaceDestroyed(SurfaceHolder holder)
		{
			Log.w(Constants.TAG, "surfaceDestroyed");
		}
	}
}
