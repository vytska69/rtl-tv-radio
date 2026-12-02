package lt.rtltv;

import android.app.Application;

public class App extends Application {
    @Override public void onCreate() {
        super.onCreate();
        Engine.init(this);
    }
}
