/* SPDX-License-Identifier: Zlib */

#include "plugin.h"

#include <poppler.h>

#include <math.h>

/* Poppler colour components are 16 bit, the core uses 0..1. */
static zathura_annotation_color_t color_from_poppler(const PopplerColor* color) {
  zathura_annotation_color_t out = {0, 0, 0, 1};
  if (color == NULL) {
    return out;
  }
  out.red   = color->red / 65535.0;
  out.green = color->green / 65535.0;
  out.blue  = color->blue / 65535.0;
  return out;
}

static PopplerColor color_to_poppler(zathura_annotation_color_t color) {
  PopplerColor out = {
      .red   = (guint)CLAMP(color.red * 65535.0, 0, 65535),
      .green = (guint)CLAMP(color.green * 65535.0, 0, 65535),
      .blue  = (guint)CLAMP(color.blue * 65535.0, 0, 65535),
  };
  return out;
}

static zathura_annotation_type_t type_from_poppler(PopplerAnnotType type) {
  switch (type) {
  case POPPLER_ANNOT_UNDERLINE:
    return ZATHURA_ANNOTATION_UNDERLINE;
  case POPPLER_ANNOT_SQUIGGLY:
    return ZATHURA_ANNOTATION_SQUIGGLY;
  case POPPLER_ANNOT_STRIKE_OUT:
    return ZATHURA_ANNOTATION_STRIKEOUT;
  case POPPLER_ANNOT_TEXT:
    return ZATHURA_ANNOTATION_NOTE;
  default:
    return ZATHURA_ANNOTATION_HIGHLIGHT;
  }
}

/* Annotation quads are PDF user space (y up); the core uses page coordinates
 * with the origin in the top left corner. */
static zathura_rectangle_t rect_from_quad(const PopplerQuadrilateral* quad, double page_height) {
  zathura_rectangle_t rect;
  rect.x1 = fmin(fmin(quad->p1.x, quad->p2.x), fmin(quad->p3.x, quad->p4.x));
  rect.x2 = fmax(fmax(quad->p1.x, quad->p2.x), fmax(quad->p3.x, quad->p4.x));
  const double top    = fmax(fmax(quad->p1.y, quad->p2.y), fmax(quad->p3.y, quad->p4.y));
  const double bottom = fmin(fmin(quad->p1.y, quad->p2.y), fmin(quad->p3.y, quad->p4.y));
  rect.y1             = page_height - top;
  rect.y2             = page_height - bottom;
  return rect;
}

static PopplerQuadrilateral quad_from_rect(zathura_rectangle_t rect, double page_height) {
  /* upper left, upper right, lower left, lower right in PDF space */
  const double top    = page_height - rect.y1;
  const double bottom = page_height - rect.y2;
  PopplerQuadrilateral quad = {
      .p1 = {rect.x1, top},
      .p2 = {rect.x2, top},
      .p3 = {rect.x1, bottom},
      .p4 = {rect.x2, bottom},
  };
  return quad;
}

static void append_rect(zathura_annotation_t* annotation, zathura_rectangle_t rect) {
  zathura_rectangle_t* copy = g_try_malloc(sizeof(zathura_rectangle_t));
  if (copy == NULL) {
    return;
  }
  *copy = rect;
  girara_list_append(annotation->rectangles, copy);
}

girara_list_t* pdf_page_annotations_get(zathura_page_t* page, void* data, zathura_error_t* error) {
  if (page == NULL || data == NULL) {
    zathura_check_set_error(error, ZATHURA_ERROR_INVALID_ARGUMENTS);
    return NULL;
  }

  PopplerPage* poppler_page = data;
  double width = 0, height = 0;
  poppler_page_get_size(poppler_page, &width, &height);
  (void)width;

  girara_list_t* list = girara_list_new();
  if (list == NULL) {
    zathura_check_set_error(error, ZATHURA_ERROR_OUT_OF_MEMORY);
    return NULL;
  }

  GList* mapping = poppler_page_get_annot_mapping(poppler_page);
  for (GList* item = mapping; item != NULL; item = item->next) {
    PopplerAnnotMapping* annot_mapping = item->data;
    PopplerAnnot* poppler_annot        = annot_mapping->annot;
    const PopplerAnnotType poppler_type = poppler_annot_get_annot_type(poppler_annot);

    switch (poppler_type) {
    case POPPLER_ANNOT_HIGHLIGHT:
    case POPPLER_ANNOT_UNDERLINE:
    case POPPLER_ANNOT_SQUIGGLY:
    case POPPLER_ANNOT_STRIKE_OUT:
    case POPPLER_ANNOT_TEXT:
      break;
    default:
      continue;
    }

    zathura_annotation_t* annotation = zathura_annotation_new(type_from_poppler(poppler_type));
    if (annotation == NULL) {
      continue;
    }
    annotation->page = zathura_page_get_index(page);

    if (poppler_type == POPPLER_ANNOT_TEXT) {
      /* the mapping area is in PDF space, flip it like a quad */
      zathura_rectangle_t rect = {
          .x1 = annot_mapping->area.x1,
          .y1 = height - annot_mapping->area.y2,
          .x2 = annot_mapping->area.x2,
          .y2 = height - annot_mapping->area.y1,
      };
      append_rect(annotation, rect);
    } else {
      GArray* quads = poppler_annot_text_markup_get_quadrilaterals(POPPLER_ANNOT_TEXT_MARKUP(poppler_annot));
      if (quads != NULL) {
        for (guint idx = 0; idx != quads->len; ++idx) {
          const PopplerQuadrilateral* quad = &g_array_index(quads, PopplerQuadrilateral, idx);
          append_rect(annotation, rect_from_quad(quad, height));
        }
        g_array_free(quads, TRUE);
      }
    }

    if (girara_list_size(annotation->rectangles) == 0) {
      zathura_annotation_free(annotation);
      continue;
    }

    PopplerColor* color = poppler_annot_get_color(poppler_annot);
    if (color != NULL) {
      annotation->color = color_from_poppler(color);
      g_free(color);
    }
    if (POPPLER_IS_ANNOT_MARKUP(poppler_annot)) {
      annotation->color.alpha = poppler_annot_markup_get_opacity(POPPLER_ANNOT_MARKUP(poppler_annot));
    }
    annotation->contents = poppler_annot_get_contents(poppler_annot);
    if (POPPLER_IS_ANNOT_MARKUP(poppler_annot)) {
      annotation->author = poppler_annot_markup_get_label(POPPLER_ANNOT_MARKUP(poppler_annot));
    }
    /* keep the annotation alive for set_contents and remove */
    annotation->data = g_object_ref(poppler_annot);

    girara_list_append(list, annotation);
  }
  poppler_page_free_annot_mapping(mapping);

  return list;
}

zathura_error_t pdf_page_annotation_add(zathura_page_t* page, void* data, zathura_annotation_t* annotation) {
  if (page == NULL || data == NULL || annotation == NULL) {
    return ZATHURA_ERROR_INVALID_ARGUMENTS;
  }
  if (girara_list_size(annotation->rectangles) == 0) {
    return ZATHURA_ERROR_INVALID_ARGUMENTS;
  }

  PopplerPage* poppler_page = data;
  zathura_document_t* document = zathura_page_get_document(page);
  PopplerDocument* poppler_document = zathura_document_get_data(document);
  if (poppler_document == NULL) {
    return ZATHURA_ERROR_UNKNOWN;
  }

  double width = 0, height = 0;
  poppler_page_get_size(poppler_page, &width, &height);
  (void)width;

  GArray* quads = g_array_sized_new(FALSE, FALSE, sizeof(PopplerQuadrilateral),
                                    girara_list_size(annotation->rectangles));
  if (quads == NULL) {
    return ZATHURA_ERROR_OUT_OF_MEMORY;
  }

  double x1 = 1e9, y1 = 1e9, x2 = -1e9, y2 = -1e9;
  for (size_t idx = 0; idx != girara_list_size(annotation->rectangles); ++idx) {
    const zathura_rectangle_t* rect = girara_list_nth(annotation->rectangles, idx);
    PopplerQuadrilateral quad       = quad_from_rect(*rect, height);
    g_array_append_val(quads, quad);
    x1 = fmin(x1, quad.p1.x);
    x2 = fmax(x2, quad.p2.x);
    y1 = fmin(y1, quad.p3.y);
    y2 = fmax(y2, quad.p1.y);
  }

  PopplerRectangle box = {.x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2};
  PopplerAnnot* poppler_annot = NULL;
  switch (annotation->type) {
  case ZATHURA_ANNOTATION_HIGHLIGHT:
    poppler_annot = poppler_annot_text_markup_new_highlight(poppler_document, &box, quads);
    break;
  case ZATHURA_ANNOTATION_UNDERLINE:
    poppler_annot = poppler_annot_text_markup_new_underline(poppler_document, &box, quads);
    break;
  case ZATHURA_ANNOTATION_SQUIGGLY:
    poppler_annot = poppler_annot_text_markup_new_squiggly(poppler_document, &box, quads);
    break;
  case ZATHURA_ANNOTATION_STRIKEOUT:
    poppler_annot = poppler_annot_text_markup_new_strikeout(poppler_document, &box, quads);
    break;
  case ZATHURA_ANNOTATION_NOTE:
    poppler_annot = poppler_annot_text_new(poppler_document, &box);
    break;
  }
  g_array_free(quads, TRUE);

  if (poppler_annot == NULL) {
    return ZATHURA_ERROR_UNKNOWN;
  }

  PopplerColor color = color_to_poppler(annotation->color);
  poppler_annot_set_color(poppler_annot, &color);
  if (POPPLER_IS_ANNOT_MARKUP(poppler_annot)) {
    /* the color has no alpha channel in the PDF; opacity lives in /CA and is
     * what poppler uses when it builds the highlight appearance stream */
    poppler_annot_markup_set_opacity(POPPLER_ANNOT_MARKUP(poppler_annot), CLAMP(annotation->color.alpha, 0.0, 1.0));
  }
  if (annotation->contents != NULL) {
    poppler_annot_set_contents(poppler_annot, annotation->contents);
  }
  if (POPPLER_IS_ANNOT_MARKUP(poppler_annot) && annotation->author != NULL) {
    poppler_annot_markup_set_label(POPPLER_ANNOT_MARKUP(poppler_annot), annotation->author);
  }

  poppler_page_add_annot(poppler_page, poppler_annot);

  if (annotation->data != NULL) {
    g_object_unref(annotation->data);
  }
  annotation->data = g_object_ref(poppler_annot);
  g_object_unref(poppler_annot);

  return ZATHURA_ERROR_OK;
}

zathura_error_t pdf_page_annotation_set_contents(zathura_page_t* page, void* data,
                                                 zathura_annotation_t* annotation, const char* contents) {
  if (page == NULL || data == NULL || annotation == NULL || annotation->data == NULL) {
    return ZATHURA_ERROR_INVALID_ARGUMENTS;
  }

  poppler_annot_set_contents(POPPLER_ANNOT(annotation->data), contents);
  g_free(annotation->contents);
  annotation->contents = g_strdup(contents);
  return ZATHURA_ERROR_OK;
}

zathura_error_t pdf_page_annotation_remove(zathura_page_t* page, void* data, zathura_annotation_t* annotation) {
  if (page == NULL || data == NULL || annotation == NULL || annotation->data == NULL) {
    return ZATHURA_ERROR_INVALID_ARGUMENTS;
  }

  poppler_page_remove_annot(data, POPPLER_ANNOT(annotation->data));
  return ZATHURA_ERROR_OK;
}

void pdf_page_annotation_free(zathura_page_t* page, void* data, zathura_annotation_t* annotation) {
  (void)page;
  (void)data;
  if (annotation == NULL || annotation->data == NULL) {
    return;
  }

  g_object_unref(annotation->data);
  annotation->data = NULL;
}
