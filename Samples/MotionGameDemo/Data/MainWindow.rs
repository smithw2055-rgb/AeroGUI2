module MotionGameDemo;

import Aero.Native;
import Aero.UI;
import Aero.UI.Motion;
import RealScript.Math;

[Observable]
public class GameHudViewModel : ViewModelBase
{
    private int _heroHp = 100;
    private int _bossHp = 100;
    private int _score = 0;
    private int _combo = 0;
    private int _wave = 1;
    private string _scoreText = "SCORE: 0";
    private string _comboText = "COMBO: x0";
    private string _waveText = "WAVE 1 - SLIME BOSS";
    private string _bossHpText = "100 / 100 HP";
    private string _heroStateText = "STATE: Idle (Blend1D)";
    private string _lastEventText = "EVENT: Ready (Space/J Slash, K Dash, Click Boss)";
    private string _hitStatusText = "COLLIDER: Standby";
    private string _cameraInfoText = "CAM: (560, 320) ZOOM 1.00x | PARALLAX 0.25 / 0.55";
    private string _bladeTag = "PWR";
    private string _autoDemoText = "AUTO-DEMO: OFF";

    public int HeroHp { get { return _heroHp; } set { SetProperty(ref _heroHp, value, "HeroHp"); } }
    public int BossHp { get { return _bossHp; } set { SetProperty(ref _bossHp, value, "BossHp"); } }
    public int Score { get { return _score; } set { SetProperty(ref _score, value, "Score"); } }
    public int Combo { get { return _combo; } set { SetProperty(ref _combo, value, "Combo"); } }
    public int Wave { get { return _wave; } set { SetProperty(ref _wave, value, "Wave"); } }
    public string ScoreText { get { return _scoreText; } set { SetProperty(ref _scoreText, value, "ScoreText"); } }
    public string ComboText { get { return _comboText; } set { SetProperty(ref _comboText, value, "ComboText"); } }
    public string WaveText { get { return _waveText; } set { SetProperty(ref _waveText, value, "WaveText"); } }
    public string BossHpText { get { return _bossHpText; } set { SetProperty(ref _bossHpText, value, "BossHpText"); } }
    public string HeroStateText { get { return _heroStateText; } set { SetProperty(ref _heroStateText, value, "HeroStateText"); } }
    public string LastEventText { get { return _lastEventText; } set { SetProperty(ref _lastEventText, value, "LastEventText"); } }
    public string HitStatusText { get { return _hitStatusText; } set { SetProperty(ref _hitStatusText, value, "HitStatusText"); } }
    public string CameraInfoText { get { return _cameraInfoText; } set { SetProperty(ref _cameraInfoText, value, "CameraInfoText"); } }
    public string BladeTag { get { return _bladeTag; } set { SetProperty(ref _bladeTag, value, "BladeTag"); } }
    public string AutoDemoText { get { return _autoDemoText; } set { SetProperty(ref _autoDemoText, value, "AutoDemoText"); } }
}

public partial class MainWindow : Page
{
    private GameHudViewModel _vm;
    private ScaleTransform _heroFacingScale;

    // Actor physics & combat state (100% RealScript-driven)
    private float _heroX = 360.0f;
    private float _heroVx = 0.0f;
    private int _heroFacing = 1;
    private bool _moveLeft = false;
    private bool _moveRight = false;
    private float _dashTimer = 0.0f;
    private float _slashHitWindow = 0.0f;
    private bool _slashScoredThisSwing = false;
    private float _heroInvulnTimer = 0.0f;
    private float _comboDecayTimer = 0.0f;
    private float _moveTargetX = -1.0f;
    private bool _autoSlashAtTarget = false;

    private float _bossX = 560.0f;
    private float _bossVx = 0.0f;
    private float _bossPatrolDir = -1.0f;
    private float _bossPulseCooldown = 3.2f;
    private float _bossRespawnTimer = 0.0f;

    // Camera spring & shake state
    private float _camX = 560.0f;
    private float _camY = 320.0f;
    private float _targetZoom = 1.0f;
    private float _camZoom = 1.0f;
    private float _camShake = 0.0f;
    private float _simClock = 0.0f;

    // Auto-demo & telemetry counters
    private bool _autoDemo = false;
    private float _autoActionTimer = 0.4f;
    private int _timelineEventCount = 0;
    private int _overlapHitCount = 0;

    public GameHudViewModel VM { get { return this._vm; } }

    public MainWindow()
    {
        this._vm = new GameHudViewModel();
        this.DataContext = this._vm;
        this.Focusable = true;
        this.InitializeComponent();

        // Configure multi-layer parallax depths inside MotionStage
        if (this.GameStage != null)
        {
            if (this.BgSkyLayer != null) { this.GameStage.SetLayerParallax(this.BgSkyLayer, 0.25f, 0.25f); }
            if (this.BgPillarsLayer != null) { this.GameStage.SetLayerParallax(this.BgPillarsLayer, 0.55f, 0.55f); }
            this.GameStage.MouseLeftButtonDown += (object s, MouseButtonEventArgs e) => { this.OnStageClick(e); };
        }

        // Bind zero-lag synchronous Timeline Events from .amob clips
        if (this.HeroView != null)
        {
            this._heroFacingScale = new ScaleTransform(1.0f, 1.0f);
            this.HeroView.RenderTransform = this._heroFacingScale;
            this.HeroView.MotionEvent += (object s, MotionEventArgs e) => { this.OnHeroMotionEvent(e); };
        }
        if (this.BossView != null)
        {
            this.BossView.MotionEvent += (object s, MotionEventArgs e) => { this.OnBossMotionEvent(e); };
        }

        // Bind HUD buttons
        if (this.BtnLeft != null) { this.BtnLeft.Click += (object s, RoutedEventArgs e) => { this.NudgeHero(-75.0f); }; }
        if (this.BtnRight != null) { this.BtnRight.Click += (object s, RoutedEventArgs e) => { this.NudgeHero(75.0f); }; }
        if (this.BtnSlash != null) { this.BtnSlash.Click += (object s, RoutedEventArgs e) => { this.TriggerSlash(); }; }
        if (this.BtnDash != null) { this.BtnDash.Click += (object s, RoutedEventArgs e) => { this.TriggerDash(); }; }
        if (this.BtnZoom != null) { this.BtnZoom.Click += (object s, RoutedEventArgs e) => { this.CycleZoom(); }; }
        if (this.BtnAuto != null) { this.BtnAuto.Click += (object s, RoutedEventArgs e) => { this.ToggleAutoDemo(); }; }
        if (this.BtnReset != null) { this.BtnReset.Click += (object s, RoutedEventArgs e) => { this.ResetArena(); }; }

        this.Loaded += (object s, RoutedEventArgs e) => { this.Focus(); };
        this.SyncActorsToStage();
        this.UpdateCamera(0.016f);
        BindingEngine.Flush();
    }

    public override void OnKeyDown(KeyEventArgs e)
    {
        if (e.Key == KeyCode.A || e.Key == KeyCode.Left)
        {
            this._moveLeft = true;
            this._moveTargetX = -1.0f;
            e.Handled = true;
        }
        else if (e.Key == KeyCode.D || e.Key == KeyCode.Right)
        {
            this._moveRight = true;
            this._moveTargetX = -1.0f;
            e.Handled = true;
        }
        else if (e.Key == KeyCode.Space || e.Key == KeyCode.J)
        {
            this.TriggerSlash();
            e.Handled = true;
        }
        else if (e.Key == KeyCode.K)
        {
            this.TriggerDash();
            e.Handled = true;
        }
        else if (e.Key == KeyCode.Q)
        {
            this._targetZoom = Math.Clampf(this._targetZoom - 0.15f, 0.75f, 1.45f);
            e.Handled = true;
        }
        else if (e.Key == KeyCode.E)
        {
            this._targetZoom = Math.Clampf(this._targetZoom + 0.15f, 0.75f, 1.45f);
            e.Handled = true;
        }
        else if (e.Key == KeyCode.R)
        {
            this.ResetArena();
            e.Handled = true;
        }
    }

    public override void OnKeyUp(KeyEventArgs e)
    {
        if (e.Key == KeyCode.A || e.Key == KeyCode.Left)
        {
            this._moveLeft = false;
            e.Handled = true;
        }
        else if (e.Key == KeyCode.D || e.Key == KeyCode.Right)
        {
            this._moveRight = false;
            e.Handled = true;
        }
    }

    private void OnStageClick(MouseButtonEventArgs e)
    {
        if (this.GameStage == null || e == null) { return; }
        this.Focus();
        Point p = e.GetPosition(this.GameStage);
        float wx = this.GameStage.ScreenToWorldX(p.X, p.Y);
        float wy = this.GameStage.ScreenToWorldY(p.X, p.Y);

        // Point-hit query directly against the Boss bone-synced collider!
        string hitCollider = this.BossView != null ? this.BossView.QueryPointHit(wx, wy, 65535) : "";
        if (hitCollider.Length > 0)
        {
            this._vm.HitStatusText = "POINT HIT: " + hitCollider + " -> Dash & Slash!";
            this._heroFacing = (this._bossX >= this._heroX) ? 1 : -1;
            this._moveTargetX = this._bossX - (float)this._heroFacing * 115.0f;
            this._autoSlashAtTarget = true;
            this.TriggerDash();
            return;
        }

        // Otherwise move hero toward clicked world X
        this._moveTargetX = Math.Clampf(wx - 120.0f, 80.0f, 1020.0f);
        this._autoSlashAtTarget = false;
        this._vm.LastEventText = "MOVE TARGET: worldX=" + ((int)wx);
    }

    public void NudgeHero(float dx)
    {
        this._heroX = Math.Clampf(this._heroX + dx, 80.0f, 1020.0f);
        this._heroFacing = dx >= 0.0f ? 1 : -1;
        this._moveTargetX = -1.0f;
        this.SyncActorsToStage();
    }

    public void TriggerSlash()
    {
        if (this.HeroView == null) { return; }
        this._slashHitWindow = 0.24f;
        this._slashScoredThisSwing = false;
        this._vm.HeroStateText = "STATE: Slash (Cross-Fade)";
        this._vm.BladeTag = "SLASH!";
        this.HeroView.FireTrigger("Trig_Slash");
        if (ParseUtil.IsNativeReady()) { Host_RequestWake(); }
    }

    public void TriggerDash()
    {
        if (this.HeroView == null) { return; }
        this._dashTimer = 0.26f;
        this._heroInvulnTimer = 0.35f;
        this._heroVx = (float)this._heroFacing * 560.0f;
        this._vm.HeroStateText = "STATE: Dash (Invuln)";
        this._vm.BladeTag = "DASH!";
        this.HeroView.FireTrigger("Trig_Dash");
        if (ParseUtil.IsNativeReady()) { Host_RequestWake(); }
    }

    public void CycleZoom()
    {
        if (this._targetZoom < 1.05f) { this._targetZoom = 1.25f; }
        else if (this._targetZoom < 1.30f) { this._targetZoom = 0.85f; }
        else { this._targetZoom = 1.0f; }
    }

    public void ToggleAutoDemo()
    {
        this._autoDemo = !this._autoDemo;
        this._vm.AutoDemoText = this._autoDemo ? "AUTO-DEMO: ON" : "AUTO-DEMO: OFF";
        if (this._autoDemo && ParseUtil.IsNativeReady()) { Host_RequestWake(); }
    }

    public void ResetArena()
    {
        this._heroX = 360.0f;
        this._heroVx = 0.0f;
        this._heroFacing = 1;
        this._moveTargetX = -1.0f;
        this._autoSlashAtTarget = false;
        this._dashTimer = 0.0f;
        this._slashHitWindow = 0.0f;
        this._heroInvulnTimer = 0.0f;
        this._bossX = 560.0f;
        this._bossVx = 0.0f;
        this._bossRespawnTimer = 0.0f;
        this._camShake = 0.0f;
        this._targetZoom = 1.0f;
        this._vm.HeroHp = 100;
        this._vm.BossHp = 100;
        this._vm.Score = 0;
        this._vm.Combo = 0;
        this._vm.Wave = 1;
        this._vm.ScoreText = "SCORE: 0";
        this._vm.ComboText = "COMBO: x0";
        this._vm.WaveText = "WAVE 1 - SLIME BOSS";
        this._vm.BossHpText = "100 / 100 HP";
        this._vm.HeroStateText = "STATE: Idle (Blend1D)";
        this._vm.LastEventText = "EVENT: Arena Reset";
        this._vm.HitStatusText = "COLLIDER: Standby";
        this._vm.BladeTag = "PWR";
        this.SyncActorsToStage();
    }

    private void OnHeroMotionEvent(MotionEventArgs e)
    {
        if (e == null) { return; }
        this._timelineEventCount = this._timelineEventCount + 1;
        this._vm.LastEventText = "SYNC EVENT #" + e.EventId + ": " + e.Name + " (" + e.StringArg + ", dmg=" + e.IntArg + ")";
        if (e.Name == "Evt_SlashImpact")
        {
            // Open peak impact window and test bone-synced OBB vs Circle immediately on the exact event frame!
            this._slashHitWindow = Math.Maxf(this._slashHitWindow, 0.14f);
            this._camShake = Math.Maxf(this._camShake, 5.0f);
            this.CheckSwordHitboxOverlap();
        }
        else if (e.Name == "Evt_DashBurst")
        {
            this._camShake = Math.Maxf(this._camShake, 4.0f);
        }
    }

    private void OnBossMotionEvent(MotionEventArgs e)
    {
        if (e == null) { return; }
        this._timelineEventCount = this._timelineEventCount + 1;
        this._vm.LastEventText = "BOSS EVENT #" + e.EventId + ": " + e.Name + " (" + e.StringArg + ")";
        if (e.Name == "Evt_BossShockwave")
        {
            this._camShake = Math.Maxf(this._camShake, 10.0f);
            float dist = Math.Absf(this._bossX - this._heroX);
            if (dist < 175.0f && this._heroInvulnTimer <= 0.0f)
            {
                this.DamageHero(e.IntArg > 0 ? e.IntArg : 12);
            }
        }
    }

    private void CheckSwordHitboxOverlap()
    {
        if (this._slashScoredThisSwing || this.GameStage == null || this._bossRespawnTimer > 0.0f) { return; }
        MotionOverlapHit[] hits = this.GameStage.QueryOverlaps(
            1,
            MotionColliderRole.Hitbox(),
            MotionColliderRole.Hurtbox());
        if (hits == null || hits.Length == 0) { return; }

        MotionOverlapHit h = hits[0];
        this._slashScoredThisSwing = true;
        this._overlapHitCount = this._overlapHitCount + 1;

        int nextCombo = this._vm.Combo + 1;
        this._vm.Combo = nextCombo;
        this._comboDecayTimer = 2.6f;

        int dmg = 20 + nextCombo * 4;
        int nextBossHp = this._vm.BossHp - dmg;
        if (nextBossHp < 0) { nextBossHp = 0; }
        this._vm.BossHp = nextBossHp;
        this._vm.Score = this._vm.Score + dmg * 10;
        this._vm.ScoreText = "SCORE: " + this._vm.Score;
        this._vm.ComboText = "COMBO: x" + nextCombo;
        this._vm.BossHpText = nextBossHp + " / 100 HP";
        this._vm.BladeTag = "CRIT x" + nextCombo;
        this._vm.HitStatusText =
            "HIT: " + h.ColliderNameA + " -> " + h.ColliderNameB +
            " @ (" + ((int)h.ContactX) + "," + ((int)h.ContactY) + ") pen=" + ((int)h.Penetration);

        // Knockback & hit reaction on Boss .amob StateMachine
        this._bossVx = (float)this._heroFacing * 280.0f;
        this._camShake = 14.0f;
        if (this.BossView != null) { this.BossView.FireTrigger("Trig_Hurt"); }

        if (nextBossHp <= 0)
        {
            this._bossRespawnTimer = 1.4f;
            this._vm.Wave = this._vm.Wave + 1;
            this._vm.WaveText = "WAVE " + this._vm.Wave + " - BOSS DEFEATED!";
        }
    }

    private void DamageHero(int dmg)
    {
        int hp = this._vm.HeroHp - dmg;
        if (hp <= 0) { hp = 100; }
        this._vm.HeroHp = hp;
        this._heroInvulnTimer = 0.85f;
        this._vm.Combo = 0;
        this._vm.ComboText = "COMBO: x0";
        this._vm.HitStatusText = "HERO HIT (-" + dmg + " HP)! Press K to Dash-Dodge";
        this._camShake = 11.0f;
    }

    private void SyncActorsToStage()
    {
        if (this.HeroView != null)
        {
            UIElement.SetCanvasLeft(this.HeroView, this._heroX);
            UIElement.SetCanvasTop(this.HeroView, 245.0f);
        }
        if (this._heroFacingScale != null)
        {
            this._heroFacingScale.ScaleX = (float)this._heroFacing;
            if (this.HeroView != null) { this.HeroView.RenderTransform = this._heroFacingScale; }
        }
        if (this.BossView != null)
        {
            UIElement.SetCanvasLeft(this.BossView, this._bossX);
            UIElement.SetCanvasTop(this.BossView, 245.0f);
        }
    }

    private void UpdateCamera(float dt)
    {
        if (this.GameStage == null) { return; }
        float desiredX = (this._heroX + this._bossX) * 0.5f + 120.0f;
        desiredX = Math.Clampf(desiredX, 340.0f, 920.0f);
        float desiredY = 330.0f;

        float followAlpha = Math.Clampf(dt * 6.5f, 0.0f, 1.0f);
        this._camX = this._camX + (desiredX - this._camX) * followAlpha;
        this._camY = this._camY + (desiredY - this._camY) * followAlpha;
        this._camZoom = this._camZoom + (this._targetZoom - this._camZoom) * Math.Clampf(dt * 5.0f, 0.0f, 1.0f);

        float shakeX = 0.0f;
        float shakeY = 0.0f;
        float shakeRot = 0.0f;
        if (this._camShake > 0.1f)
        {
            shakeX = Math.Sinf(this._simClock * 68.0f) * this._camShake;
            shakeY = Math.Cosf(this._simClock * 53.0f) * this._camShake * 0.6f;
            shakeRot = Math.Sinf(this._simClock * 41.0f) * (this._camShake * 0.12f);
            this._camShake = Math.Maxf(0.0f, this._camShake - dt * 36.0f);
        }

        this.GameStage.SetCamera(this._camX + shakeX, this._camY + shakeY, this._camZoom, shakeRot);
        int zoomPct = (int)(this._camZoom * 100.0f + 0.5f);
        this._vm.CameraInfoText =
            "CAM: (" + ((int)this._camX) + ", " + ((int)this._camY) + ") ZOOM " + zoomPct + "% | PARALLAX 0.25 / 0.55";
    }

    public void StepGame(float dt)
    {
        if (dt <= 0.0f) { return; }
        float step = Math.Clampf(dt, 0.001f, 0.05f);
        this._simClock = this._simClock + step;

        // Optional Auto-Demo AI choreographer
        if (this._autoDemo)
        {
            this._autoActionTimer = this._autoActionTimer - step;
            float dxBoss = this._bossX - this._heroX;
            this._heroFacing = dxBoss >= 0.0f ? 1 : -1;
            if (Math.Absf(dxBoss) > 135.0f)
            {
                this._moveTargetX = this._bossX - (float)this._heroFacing * 110.0f;
            }
            else if (this._autoActionTimer <= 0.0f)
            {
                this.TriggerSlash();
                this._autoActionTimer = 0.65f;
            }
        }

        // Hero movement & Blend1D MoveSpeed driver
        float moveDir = 0.0f;
        if (this._moveLeft) { moveDir = moveDir - 1.0f; }
        if (this._moveRight) { moveDir = moveDir + 1.0f; }
        if (moveDir == 0.0f && this._moveTargetX >= 0.0f)
        {
            float diff = this._moveTargetX - this._heroX;
            if (Math.Absf(diff) > 14.0f)
            {
                moveDir = diff > 0.0f ? 1.0f : -1.0f;
            }
            else
            {
                this._moveTargetX = -1.0f;
                if (this._autoSlashAtTarget)
                {
                    this._autoSlashAtTarget = false;
                    this.TriggerSlash();
                }
            }
        }

        if (this._dashTimer > 0.0f)
        {
            this._dashTimer = Math.Maxf(0.0f, this._dashTimer - step);
            this._heroVx = this._heroVx * Math.Maxf(0.0f, 1.0f - step * 3.5f);
        }
        else
        {
            float targetVx = moveDir * 310.0f;
            this._heroVx = this._heroVx + (targetVx - this._heroVx) * Math.Clampf(step * 14.0f, 0.0f, 1.0f);
            if (moveDir > 0.1f) { this._heroFacing = 1; }
            else if (moveDir < -0.1f) { this._heroFacing = -1; }
        }

        this._heroX = Math.Clampf(this._heroX + this._heroVx * step, 80.0f, 1020.0f);
        float speedNorm = Math.Clampf(Math.Absf(this._heroVx) / 280.0f, 0.0f, 1.0f);
        if (this.HeroView != null)
        {
            this.HeroView.SetNumber("MoveSpeed", speedNorm);
        }
        if (this._slashHitWindow <= 0.0f && this._dashTimer <= 0.0f)
        {
            this._vm.HeroStateText = speedNorm > 0.15f ? "STATE: Run (Blend1D)" : "STATE: Idle (Blend1D)";
            this._vm.BladeTag = this._vm.Combo > 0 ? ("x" + this._vm.Combo) : "PWR";
        }

        // Boss patrol, knockback & wave respawn
        if (this._bossRespawnTimer > 0.0f)
        {
            this._bossRespawnTimer = Math.Maxf(0.0f, this._bossRespawnTimer - step);
            if (this._bossRespawnTimer <= 0.0f)
            {
                this._vm.BossHp = 100;
                this._vm.BossHpText = "100 / 100 HP";
                this._vm.WaveText = "WAVE " + this._vm.Wave + " - SLIME BOSS";
                this._bossX = this._heroX < 540.0f ? 740.0f : 320.0f;
            }
        }
        else
        {
            this._bossVx = this._bossVx * Math.Maxf(0.0f, 1.0f - step * 7.0f);
            float patrolSpeed = 64.0f + (float)this._vm.Wave * 8.0f;
            this._bossX = this._bossX + (this._bossPatrolDir * patrolSpeed + this._bossVx) * step;
            if (this._bossX < 280.0f) { this._bossX = 280.0f; this._bossPatrolDir = 1.0f; }
            if (this._bossX > 900.0f) { this._bossX = 900.0f; this._bossPatrolDir = -1.0f; }

            this._bossPulseCooldown = this._bossPulseCooldown - step;
            if (this._bossPulseCooldown <= 0.0f)
            {
                this._bossPulseCooldown = 3.6f;
                if (this.BossView != null) { this.BossView.FireTrigger("Trig_Pulse"); }
            }
        }

        this.SyncActorsToStage();

        // Active slash Hitbox vs Hurtbox query
        if (this._slashHitWindow > 0.0f)
        {
            this._slashHitWindow = Math.Maxf(0.0f, this._slashHitWindow - step);
            this.CheckSwordHitboxOverlap();
        }

        // Boss contact hitbox check vs Hero hurtbox (Layer 2)
        if (this._heroInvulnTimer > 0.0f)
        {
            this._heroInvulnTimer = Math.Maxf(0.0f, this._heroInvulnTimer - step);
        }
        else if (this.GameStage != null && this._bossRespawnTimer <= 0.0f)
        {
            MotionOverlapHit[] contactHits = this.GameStage.QueryOverlaps(
                2,
                MotionColliderRole.Hitbox(),
                MotionColliderRole.Hurtbox());
            if (contactHits != null && contactHits.Length > 0)
            {
                this.DamageHero(10);
            }
        }

        // Combo decay
        if (this._comboDecayTimer > 0.0f)
        {
            this._comboDecayTimer = Math.Maxf(0.0f, this._comboDecayTimer - step);
            if (this._comboDecayTimer <= 0.0f && this._vm.Combo > 0)
            {
                this._vm.Combo = 0;
                this._vm.ComboText = "COMBO: x0";
            }
        }

        this.UpdateCamera(step);

        if (ParseUtil.IsNativeReady())
        {
            Host_RequestWake();
        }
    }

    // Telemetry helpers for automated verification
    public int GetBossHp() { return this._vm != null ? this._vm.BossHp : -1; }
    public int GetScore() { return this._vm != null ? this._vm.Score : -1; }
    public int GetTimelineEventCount() { return this._timelineEventCount; }
    public int GetOverlapHitCount() { return this._overlapHitCount; }
    public bool IsHeroLoaded() { return this.HeroView != null && this.HeroView.IsSourceLoaded; }
    public bool IsBossLoaded() { return this.BossView != null && this.BossView.IsSourceLoaded; }
}

public static MainWindow CreateMainWindow()
{
    return new MainWindow();
}
