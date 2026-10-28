# Add project specific ProGuard rules here.
# You can control the set of applied configuration files using the
# proguardFiles setting in build.gradle.kts.
#
# For more details, see
#   http://developer.android.com/guide/developing/tools/proguard.html

# If your project uses WebView with JS, uncomment the following
# and specify the fully qualified class name to the JavaScript interface
# class:
#-keepclassmembers class fqcn.of.javascript.interface.for.webview {
#   public *;
#}

# Uncomment this to preserve the line number information for
# debugging stack traces.
#-keepattributes SourceFile,LineNumberTable

# If you keep the line number information, uncomment this to
# hide the original source file name.
#-renamesourcefileattribute SourceFile
-keep class com.multicraft.game.GameActivity {
	public <methods>;
	void showDialog(java.lang.String, java.lang.String, int);
	java.lang.String getDialogValue();
	float getDensity();
	int getMaxRefreshRate();
	void notifyServerConnect(boolean);
	void notifyExitGame();
	boolean openURI(java.lang.String, boolean);
	void finishGame(java.lang.String);
	void handleError(java.lang.String);
	boolean upgrade(java.lang.String, java.lang.String);
	java.lang.String getSecretKey(java.lang.String);
	void hideSplashScreen();
	boolean needsExtractAssets();
	boolean isGooglePC();
	java.lang.String getRecommendedDriver();
	void vibrationEffect(int);
	void showEditMenu(int, int, int, int, java.lang.String);
	void showConsoleField(int, int, int, int, java.lang.String, java.lang.String);
	void hideConsoleField();
	void replaceConsoleFieldText(java.lang.String, java.lang.String);
	void hideConsoleKeyboard();
	int getConsoleFieldHeight(int);
}
-keepclasseswithmembernames,includedescriptorclasses class * {
	native <methods>;
}
