// reader.c
// Added missing state variables for panning and recentering.

#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <math.h>

#define SHM_NAME "/gtk_pos_shm"
#define WIDTH 600
#define HEIGHT 600

typedef struct {
    double x;
    double y;
} Point;

#define LOGICAL_RANGE 8.0 // View of -4σ to +4σ

#define POINT_BUFFER_SIZE 4096
typedef struct { Point points[POINT_BUFFER_SIZE]; volatile int head; volatile int tail; } PointBuffer;

#define MAX_TRAIL_LENGTH 1024

// --- Application State ---
static GtkWidget *drawing_area, *spot_size_slider, *trail_length_slider;
static GtkWidget *fade_slider, *fps_slider, *zoom_slider;
static GtkLabel *fade_value_label, *fps_value_label, *zoom_value_label, *spot_size_label, *coords_label, *cursor_coords_label, *trail_length_label;
static Point *shared_point;
static Point last_spot_screen = {0,0};
static Point g_trail_buffer[MAX_TRAIL_LENGTH];
static float g_decay_factor = 0.995f;
static double g_zoom_level = 1.0, g_spot_size = 7.0;
static guint g_render_timer_id = 0;
static gboolean g_show_crosshair = FALSE, g_show_trail = FALSE;
static int g_current_trail_length = 128;
static int g_widget_width = WIDTH, g_widget_height = HEIGHT;
static PointBuffer g_point_buffer;
static int g_trail_head = 0;
static cairo_surface_t *g_fuzzy_spot_stamp = NULL;
static cairo_surface_t *g_heatmap_surface = NULL;
#define MAX_SPOT_SIZE 20.0

// FIX: Added missing state variables for panning
static double g_pan_x = 0.0, g_pan_y = 0.0;
static double g_pan_start_x = 0.0, g_pan_start_y = 0.0;


// --- Forward Declarations & Callbacks (most are condensed for brevity) ---
static gboolean render_frame(gpointer user_data);
static void on_framerate_slider_changed(GtkRange *range, gpointer user_data);
static void on_fade_slider_changed(GtkRange *range, gpointer user_data){g_decay_factor = 1.0 - pow(10.0, -gtk_range_get_value(range)); char b[50]; snprintf(b,sizeof(b),"%.2f",gtk_range_get_value(range)); gtk_label_set_text(fade_value_label,b);}
static void on_zoom_slider_changed(GtkRange *range, gpointer user_data){g_zoom_level=gtk_range_get_value(range); char b[50]; snprintf(b,sizeof(b),"%.2fx",g_zoom_level); gtk_label_set_text(zoom_value_label,b); gtk_widget_queue_draw(drawing_area);}
static void on_spot_size_slider_changed(GtkRange *range, gpointer user_data){g_spot_size=gtk_range_get_value(range); char b[50]; snprintf(b,sizeof(b),"%.1f px",g_spot_size); gtk_label_set_text(spot_size_label,b);}
static gboolean on_drawing_area_scroll(GtkEventControllerScroll *c, double dx, double dy, gpointer ud){GtkScale*s=GTK_SCALE(ud); GtkAdjustment*a=gtk_range_get_adjustment(GTK_RANGE(s)); double v=gtk_adjustment_get_value(a),n; double z=1.1; if(dy<0){n=v*z;}else{n=v/z;} double l=gtk_adjustment_get_lower(a),u=gtk_adjustment_get_upper(a); n=fmax(l,fmin(u,n)); gtk_range_set_value(GTK_RANGE(s),n); return GDK_EVENT_STOP;}
static void on_drawing_area_motion(GtkEventControllerMotion *c, double x, double y, gpointer ud){cairo_matrix_t m;cairo_matrix_init_identity(&m);cairo_matrix_translate(&m,g_widget_width/2.0,g_widget_height/2.0);cairo_matrix_scale(&m,g_zoom_level,g_zoom_level);cairo_matrix_translate(&m,-g_widget_width/2.0,-g_widget_height/2.0);cairo_matrix_translate(&m,-g_pan_x,-g_pan_y);cairo_matrix_invert(&m);double ux=x,uy=y;cairo_matrix_transform_point(&m,&ux,&uy);double scale = fmin(g_widget_width, g_widget_height)/LOGICAL_RANGE;double dx=(ux-g_widget_width/2.0)/scale;double dy=-(uy-g_widget_height/2.0)/scale;char b[50];snprintf(b,sizeof(b),"Cursor: %5.2f, %5.2f",dx,dy);gtk_label_set_text(cursor_coords_label,b);}
static void on_drawing_area_leave(GtkEventControllerMotion *c, gpointer ud){gtk_label_set_text(cursor_coords_label,"Cursor:     -,     -");}
static void on_crosshair_toggled(GtkToggleButton *b, gpointer ud){g_show_crosshair=gtk_toggle_button_get_active(b); gtk_widget_queue_draw(drawing_area);}
static void on_trail_toggled(GtkToggleButton *b, gpointer ud){g_show_trail=gtk_toggle_button_get_active(b); if(!g_show_trail){for(int i=0;i<MAX_TRAIL_LENGTH;i++){g_trail_buffer[i].x=-1;}}gtk_widget_queue_draw(drawing_area);}
static void on_trail_length_slider_changed(GtkRange *range, gpointer user_data){g_current_trail_length=gtk_range_get_value(range); char b[50]; snprintf(b,sizeof(b),"%d pts",g_current_trail_length); gtk_label_set_text(trail_length_label,b);}
static void on_recenter_clicked(GtkButton *b, gpointer ud){g_pan_x=0.0; g_pan_y=0.0; gtk_range_set_value(GTK_RANGE(zoom_slider),1.0); gtk_widget_queue_draw(drawing_area);}
static void on_drag_begin(GtkGestureDrag *g, double x, double y, gpointer ud){g_pan_start_x=g_pan_x; g_pan_start_y=g_pan_y;}
static void on_drag_update(GtkGestureDrag *g, double x, double y, gpointer ud){g_pan_x=g_pan_start_x-(x/g_zoom_level); g_pan_y=g_pan_start_y-(y/g_zoom_level); gtk_widget_queue_draw(drawing_area);}
static void on_clear_button_clicked(GtkButton *b, gpointer ud){if(g_heatmap_surface){cairo_t*c=cairo_create(g_heatmap_surface);cairo_set_operator(c,CAIRO_OPERATOR_CLEAR);cairo_paint(c);cairo_destroy(c);}for(int i=0;i<MAX_TRAIL_LENGTH;i++){g_trail_buffer[i].x=-1.0;}gtk_widget_queue_draw(drawing_area);}

// --- Core Logic ---

static gboolean acquire_data(gpointer user_data){if(!shared_point)return G_SOURCE_CONTINUE; int next_head=(g_point_buffer.head+1)%POINT_BUFFER_SIZE; if(next_head==g_point_buffer.tail){return G_SOURCE_CONTINUE;} g_point_buffer.points[g_point_buffer.head].x=shared_point->x; g_point_buffer.points[g_point_buffer.head].y=shared_point->y; g_point_buffer.head=next_head; return G_SOURCE_CONTINUE;}
static gboolean render_frame(gpointer user_data){if(!drawing_area||!g_heatmap_surface)return G_SOURCE_CONTINUE; double scale=fmin(g_widget_width, g_widget_height)/LOGICAL_RANGE; cairo_t *cr_heatmap=cairo_create(g_heatmap_surface); double decay_alpha=1.0-g_decay_factor; cairo_set_source_rgba(cr_heatmap,0,0,0,decay_alpha); cairo_set_operator(cr_heatmap,CAIRO_OPERATOR_OVER); cairo_paint(cr_heatmap); cairo_set_operator(cr_heatmap,CAIRO_OPERATOR_ADD); while(g_point_buffer.tail!=g_point_buffer.head){Point p=g_point_buffer.points[g_point_buffer.tail]; char coords_buffer[50]; snprintf(coords_buffer,sizeof(coords_buffer),"Spot: %5.2f, %5.2f",p.x,p.y); gtk_label_set_text(coords_label,coords_buffer); last_spot_screen.x=p.x*scale+(g_widget_width/2.0); last_spot_screen.y=-p.y*scale+(g_widget_height/2.0); g_trail_buffer[g_trail_head]=last_spot_screen; g_trail_head=(g_trail_head+1)%MAX_TRAIL_LENGTH; double center_x=last_spot_screen.x; double center_y=last_spot_screen.y; cairo_set_source_rgba(cr_heatmap,1.0,0.8,0.2,0.1); double r=MAX_SPOT_SIZE,s=g_spot_size/r; cairo_save(cr_heatmap); cairo_translate(cr_heatmap,center_x,center_y); cairo_scale(cr_heatmap,s,s); cairo_translate(cr_heatmap,-r,-r); cairo_mask_surface(cr_heatmap,g_fuzzy_spot_stamp,0,0); cairo_restore(cr_heatmap); g_point_buffer.tail=(g_point_buffer.tail+1)%POINT_BUFFER_SIZE;} cairo_destroy(cr_heatmap); gtk_widget_queue_draw(drawing_area); return G_SOURCE_CONTINUE;}
static void on_framerate_slider_changed(GtkRange *range, gpointer user_data){guint fps=gtk_range_get_value(range); guint timeout_ms=1000/fps; char b[50]; snprintf(b,sizeof(b),"%d FPS",fps); gtk_label_set_text(fps_value_label,b); if(g_render_timer_id>0)g_source_remove(g_render_timer_id); g_render_timer_id=g_timeout_add(timeout_ms,render_frame,NULL);}
static void draw_function(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data){
    g_widget_width = width; g_widget_height = height;
    if (g_heatmap_surface == NULL) { g_heatmap_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height); }
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0); cairo_paint(cr);
    cairo_save(cr);
    cairo_translate(cr, width/2.0, height/2.0); cairo_scale(cr, g_zoom_level, g_zoom_level); cairo_translate(cr, -width/2.0, -height/2.0);
    cairo_translate(cr, -g_pan_x, -g_pan_y);
    cairo_set_source_surface(cr, g_heatmap_surface, 0, 0); cairo_paint(cr);
    if(g_show_crosshair){double scale=fmin(width,height)/LOGICAL_RANGE; cairo_set_source_rgba(cr,0.8,0.8,0.8,0.4); double line_width=1.0/g_zoom_level; cairo_set_line_width(cr,line_width); double dashes[]={4.0*line_width,4.0*line_width}; cairo_set_dash(cr,dashes,2,0); for (int i=1; i<=3; ++i){cairo_arc(cr,width/2.0,height/2.0,(double)i*scale,0,2*M_PI); cairo_stroke(cr);} cairo_set_dash(cr,NULL,0,0); cairo_set_source_rgba(cr,0.8,0.8,0.8,0.5); cairo_move_to(cr,0,height/2.0); cairo_line_to(cr,width,height/2.0); cairo_stroke(cr); cairo_move_to(cr,width/2.0,0); cairo_line_to(cr,width/2.0,height); cairo_stroke(cr);}
    if(g_show_trail){cairo_set_line_width(cr,2.0/g_zoom_level); cairo_set_line_cap(cr,CAIRO_LINE_CAP_ROUND); for(int i=0; i<g_current_trail_length-1; ++i){int current_idx=(g_trail_head-1-i+MAX_TRAIL_LENGTH)%MAX_TRAIL_LENGTH; int prev_idx=(current_idx-1+MAX_TRAIL_LENGTH)%MAX_TRAIL_LENGTH; Point p1=g_trail_buffer[current_idx]; Point p2=g_trail_buffer[prev_idx]; if(p1.x<0||p2.x<0)continue; double alpha=0.8*(1.0-((double)i/(g_current_trail_length-1))); cairo_set_source_rgba(cr,1.0,1.0,1.0,alpha); cairo_move_to(cr,p1.x,p1.y); cairo_line_to(cr,p2.x,p2.y); cairo_stroke(cr);}}
    cairo_set_source_rgb(cr,1.0,1.0,0.0); cairo_arc(cr,last_spot_screen.x,last_spot_screen.y,5,0,2*M_PI); cairo_fill(cr);
    cairo_set_source_rgb(cr,0,0,0); cairo_arc(cr,last_spot_screen.x,last_spot_screen.y,5,0,2*M_PI); cairo_set_line_width(cr,1.0/g_zoom_level); cairo_stroke(cr);
    cairo_restore(cr);
    double bar_screen_length=100.0; double scale=fmin(width,height)/LOGICAL_RANGE; double bar_logical_length=bar_screen_length/(scale*g_zoom_level); char bar_text[50]; snprintf(bar_text,sizeof(bar_text),"%.2f \u03C3",bar_logical_length); double bar_x=20.0,bar_y=height-20.0; cairo_set_source_rgb(cr,1.0,1.0,1.0); cairo_set_line_width(cr,2.0); cairo_move_to(cr,bar_x,bar_y); cairo_line_to(cr,bar_x+bar_screen_length,bar_y); cairo_move_to(cr,bar_x,bar_y-5); cairo_line_to(cr,bar_x,bar_y+5); cairo_move_to(cr,bar_x+bar_screen_length,bar_y-5); cairo_line_to(cr,bar_x+bar_screen_length,bar_y+5); cairo_stroke(cr); cairo_text_extents_t extents; cairo_select_font_face(cr,"sans-serif",CAIRO_FONT_SLANT_NORMAL,CAIRO_FONT_WEIGHT_NORMAL); cairo_set_font_size(cr,12.0); cairo_text_extents(cr,bar_text,&extents); cairo_move_to(cr,bar_x+(bar_screen_length/2.0)-(extents.width/2.0),bar_y-15); cairo_show_text(cr,bar_text);}
static void activate(GtkApplication *app, gpointer user_data) {
    GtkWidget *window, *top_level_box, *main_box, *controls_grid, *button_box;
    GtkWidget *crosshair_toggle, *trail_toggle, *recenter_button, *clear_button;
    GtkWidget *trail_label_title;

    window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Realtime Spot & Heatmap");
    gtk_window_set_default_size(GTK_WINDOW(window), WIDTH, HEIGHT + 180);
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    top_level_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_set_margin_start(top_level_box, 5); gtk_widget_set_margin_end(top_level_box, 5);
    gtk_widget_set_margin_top(top_level_box, 5); gtk_widget_set_margin_bottom(top_level_box, 5);
    gtk_window_set_child(GTK_WINDOW(window), top_level_box);
    drawing_area = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(drawing_area), draw_function, NULL, NULL);
    gtk_widget_set_vexpand(drawing_area, TRUE);
    gtk_box_append(GTK_BOX(top_level_box), drawing_area);
    controls_grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(controls_grid), 5); gtk_grid_set_row_spacing(GTK_GRID(controls_grid), 3);
    gtk_box_append(GTK_BOX(top_level_box), controls_grid);
    coords_label = GTK_LABEL(gtk_label_new("")); cursor_coords_label = GTK_LABEL(gtk_label_new(""));
    PangoAttrList *attrs = pango_attr_list_new(); pango_attr_list_insert(attrs, pango_attr_family_new("monospace"));
    gtk_label_set_attributes(coords_label, attrs); gtk_label_set_attributes(cursor_coords_label, attrs);
    pango_attr_list_unref(attrs);
    gtk_widget_set_halign(GTK_WIDGET(coords_label), GTK_ALIGN_START); gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(coords_label), 0, 0, 2, 1);
    gtk_widget_set_halign(GTK_WIDGET(cursor_coords_label), GTK_ALIGN_END); gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(cursor_coords_label), 2, 0, 1, 1);
    GtkWidget *fade_title_label = gtk_label_new("Persistence (log):");
    fade_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1.5, 5.0, 0.05);
    gtk_widget_set_hexpand(fade_slider, TRUE);
    gtk_range_set_value(GTK_RANGE(fade_slider), 2.3);
    fade_value_label = GTK_LABEL(gtk_label_new(""));
    gtk_grid_attach(GTK_GRID(controls_grid), fade_title_label, 0, 1, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), fade_slider, 1, 1, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(fade_value_label), 2, 1, 1, 1);
    GtkWidget *fps_title_label = gtk_label_new("Frame Rate:");
    fps_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 30, 1);
    gtk_widget_set_hexpand(fps_slider, TRUE); gtk_range_set_value(GTK_RANGE(fps_slider), 30);
    fps_value_label = GTK_LABEL(gtk_label_new(""));
    gtk_grid_attach(GTK_GRID(controls_grid), fps_title_label, 0, 2, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), fps_slider, 1, 2, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(fps_value_label), 2, 2, 1, 1);
    GtkWidget *zoom_title_label = gtk_label_new("Zoom:");
    zoom_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.5, 4.0, 0.1);
    gtk_widget_set_hexpand(zoom_slider, TRUE); gtk_range_set_value(GTK_RANGE(zoom_slider), g_zoom_level);
    zoom_value_label = GTK_LABEL(gtk_label_new(""));
    gtk_grid_attach(GTK_GRID(controls_grid), zoom_title_label, 0, 3, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), zoom_slider, 1, 3, 1, 1); gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(zoom_value_label), 2, 3, 1, 1);
    spot_size_label = GTK_LABEL(gtk_label_new("Spot Size:"));
    spot_size_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1.0, 20.0, 0.5);
    gtk_widget_set_hexpand(spot_size_slider, TRUE); gtk_range_set_value(GTK_RANGE(spot_size_slider), g_spot_size);
    gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(spot_size_label), 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(controls_grid), spot_size_slider, 1, 4, 2, 1);
    trail_label_title = gtk_label_new("Trail Length:");
    trail_length_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 10, MAX_TRAIL_LENGTH, 10);
    gtk_widget_set_hexpand(trail_length_slider, TRUE);
    gtk_range_set_value(GTK_RANGE(trail_length_slider), g_current_trail_length);
    trail_length_label = GTK_LABEL(gtk_label_new(""));
    gtk_grid_attach(GTK_GRID(controls_grid), trail_label_title, 0, 5, 1, 1);
    gtk_grid_attach(GTK_GRID(controls_grid), trail_length_slider, 1, 5, 1, 1);
    gtk_grid_attach(GTK_GRID(controls_grid), GTK_WIDGET(trail_length_label), 2, 5, 1, 1);
    
    button_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_widget_set_halign(GTK_WIDGET(button_box), GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(top_level_box), GTK_WIDGET(button_box));
    clear_button = gtk_button_new_with_label("Clear");
    recenter_button = gtk_button_new_with_label("Recenter");
    crosshair_toggle = gtk_toggle_button_new_with_label("Crosshair");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(crosshair_toggle), g_show_crosshair);
    trail_toggle = gtk_toggle_button_new_with_label("Trail");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(trail_toggle), g_show_trail);
    gtk_box_append(GTK_BOX(button_box), clear_button);
    gtk_box_append(GTK_BOX(button_box), recenter_button);
    gtk_box_append(GTK_BOX(button_box), crosshair_toggle);
    gtk_box_append(GTK_BOX(button_box), trail_toggle);
    
    g_signal_connect(fade_slider, "value-changed", G_CALLBACK(on_fade_slider_changed), NULL);
    g_signal_connect(fps_slider, "value-changed", G_CALLBACK(on_framerate_slider_changed), NULL);
    g_signal_connect(zoom_slider, "value-changed", G_CALLBACK(on_zoom_slider_changed), NULL);
    g_signal_connect(spot_size_slider, "value-changed", G_CALLBACK(on_spot_size_slider_changed), NULL);
    g_signal_connect(trail_length_slider, "value-changed", G_CALLBACK(on_trail_length_slider_changed), NULL);
    g_signal_connect(crosshair_toggle, "toggled", G_CALLBACK(on_crosshair_toggled), NULL);
    g_signal_connect(trail_toggle, "toggled", G_CALLBACK(on_trail_toggled), NULL);
    g_signal_connect(recenter_button, "clicked", G_CALLBACK(on_recenter_clicked), NULL);
    g_signal_connect(clear_button, "clicked", G_CALLBACK(on_clear_button_clicked), NULL);
    
    GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(scroll, "scroll", G_CALLBACK(on_drawing_area_scroll), zoom_slider);
    gtk_widget_add_controller(drawing_area, scroll);
    
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), NULL);
    g_signal_connect(drag, "drag-update", G_CALLBACK(on_drag_update), NULL);
    gtk_widget_add_controller(drawing_area, GTK_EVENT_CONTROLLER(drag));
    
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(on_drawing_area_motion), NULL);
    g_signal_connect(motion, "leave", G_CALLBACK(on_drawing_area_leave), NULL);
    gtk_widget_add_controller(drawing_area, motion);

    on_fade_slider_changed(GTK_RANGE(fade_slider), NULL);
    on_zoom_slider_changed(GTK_RANGE(zoom_slider), NULL);
    on_spot_size_slider_changed(GTK_RANGE(spot_size_slider), NULL);
    on_drawing_area_leave(NULL, NULL);
    on_trail_length_slider_changed(GTK_RANGE(trail_length_slider), NULL);
    on_framerate_slider_changed(GTK_RANGE(fps_slider), NULL);
    
    gtk_window_present(GTK_WINDOW(window));
}

cairo_surface_t* create_fuzzy_stamp_surface(double radius) {int size=(int)(radius*2.0); cairo_surface_t*s=cairo_image_surface_create(CAIRO_FORMAT_A8,size,size); cairo_t*c=cairo_create(s); cairo_pattern_t*p=cairo_pattern_create_radial(radius,radius,0,radius,radius,radius); cairo_pattern_add_color_stop_rgba(p,0.0,1,1,1,1); cairo_pattern_add_color_stop_rgba(p,1.0,1,1,1,0); cairo_set_source(c,p); cairo_paint(c); cairo_pattern_destroy(p); cairo_destroy(c); return s;}
int main(int argc, char **argv) {
    GtkApplication *app; int status; int shm_fd;
    g_point_buffer.head = 0; g_point_buffer.tail = 0;
    for (int i = 0; i < MAX_TRAIL_LENGTH; i++) { g_trail_buffer[i].x = -1.0; }
    shm_fd = shm_open(SHM_NAME, O_RDONLY, 0666);
    if(shm_fd == -1){fprintf(stderr, "Error: Could not open shared memory '%s'.\nIs the 'writer' program running?\n", SHM_NAME); return 1;}
    shared_point = mmap(NULL, sizeof(Point), PROT_READ, MAP_SHARED, shm_fd, 0);
    if(shared_point == MAP_FAILED){perror("mmap"); close(shm_fd); return 1;}
    g_fuzzy_spot_stamp = create_fuzzy_stamp_surface(MAX_SPOT_SIZE);
    app = gtk_application_new("com.example.gtk.shmreader", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_timeout_add(1, acquire_data, NULL);
    status = g_application_run(G_APPLICATION(app), argc, argv);
    if (g_render_timer_id > 0) g_source_remove(g_render_timer_id);
    if (g_fuzzy_spot_stamp) { cairo_surface_destroy(g_fuzzy_spot_stamp); }
    if (g_heatmap_surface) { cairo_surface_destroy(g_heatmap_surface); }
    g_object_unref(app);
    munmap(shared_point, sizeof(Point));
    close(shm_fd);
    shm_unlink(SHM_NAME);
    return status;
}

